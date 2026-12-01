# Minecraft Bedrock 1.26.60.05 `0x53344e0`（地形プリレンダー）調査レポート

- **対象バイナリ**: `C:\Users\dora7\AppData\Local\LeviLauncher\Instances\マイ1.26.60.05インスタンス\Minecraft.Windows.exe`（Image Base: `0x140000000`）
- **参照シンボルマップ**: `C:\Users\dora7\AppData\Local\LeviLauncher\Instances\マイ1.26.60.05インスタンス\mods\Strontium\symbols\map.txt`
- **参照SDK**: LeviLamina `26.60.8` ヘッダ
- **調査方法**: 静的逆アセンブル（`llvm-objdump`）・PE `.rdata` RTTI/定数抽出・コールグラフ解析（ゲーム実機実行なし）

---

## エグゼクティブサマリー

1. **関数正体**: RVA `0x53344e0`（コードサイズ約 24 KB: `0x53344e0..0x533a41c`）は **`LevelBuilder::_prepareRenderChunkRenderList`** である（内部ラムダの RTTI 文字列から確定）。`LevelRenderer::preRenderUpdate` (`0x5359660`) 内の `0x535c579` から毎フレーム1回呼ばれる。
2. **VV ON で約3倍重くなる根本原因**:
   - Deferred / Vibrant Visuals（VV）有効時は、`LevelRendererShadowCamera`（`LR+0x490`）および `mLevelRendererCloudShadowCamera`（`LR+0x4a0`）がアクティブになり、`LevelBuilder::mCameras`（`this+0x130`）のカメラ数が **1台 → 2〜3台** になる。
   - `mCameras.size() >= 2` の分岐（`0x53346fe..0x5334710` → `0x246(%rbp) = 1`）により、VV OFF では**完全にスキップされていた**「スタックローカルハッシュテーブルによる全カメラ可視チャンクの重複排除パス（12バイト FNV-1a + 再ハッシュ + 統合コピー）」が毎フレーム実行される。
   - プレイヤー視界外の背後・側面・上空のシャドウキャスターを含む **全カメラの可視チャンクの和集合（ユニオン）** が生成され、対象チャンク数 `N` が 2〜3 倍に増加する。しかもその全 `N` チャンクが `mViewArea` 解決（毎チャンク `shared_ptr` アトミック増減付き）→ `std::sort` → `mCameras[0]` への `queueChunk` (`0x537dde0`, 近距離17レイヤー / 遠距離10レイヤー走査) にそのまま流れ込む。
3. **キャッシュ可能性と重要制約**:
   - 上流の `LevelRenderer::preRenderUpdate` (`0x535b57c..0x535bdf0`) はカメラ静止時にカリング計算本体 (`culler->vfunc+0x8`) を既にスキップしているが、下流の `0x53344e0` は毎フレーム全処理を再実行している。
   - ただし `LevelRendererPlayer::createViewRenderObject` (`0x5391810`, 命令 `0x53924c5..0x53924cc`) が `player->mChunkRenderObjects` (`+0x960`) の `std::unique_ptr` を `ViewRenderObject` へ **`std::move` して `nullptr` 化**するため、単純に `0x53344e0` をスキップするだけでは次フレームの地形が消失する。
4. **最有力最適化候補**:
   - **最優先（低リスク・移動中も常時有効）**: `TerrainMaterialVariationManager::getMaterial` (`0x5ac9680`) の O(1) フラット LUT 化と、`LevelRendererCamera::queueChunk` (`0x537dde0`) / `_addToRenderChunkQueue` (`0x537dad0`) の非空レイヤービットマスク化＋重複 `getRangeIndices` 排除。
   - **次点（高効果・移動中も常時有効）**: `0x53344e0` の Phase 1 重複排除（空間ビット配列/再利用ハッシュ表）と Phase 2/3 の `mViewArea` 参照における `shared_ptr` アトミック増減排除。

---

## 0. 関数の同定と呼び出し規約

### 関数名とシグネチャ
`.rdata` 上の RTTI 文字列に以下が存在し、`0x53344e0` 内で生成されるカリング用コールバック（`0x53d9b80`）と一致する。

```text
.?AV<lambda_41>@?0??_prepareRenderChunkRenderList@LevelBuilder@@IEAAXAEBVVec3@@0M_N@Z@
```

- **関数名**: `LevelBuilder::_prepareRenderChunkRenderList(Vec3 const&, Vec3 const&, float, bool)`
- **呼び出し元**: `LevelRenderer::preRenderUpdate` (`0x5359660`) 内 `0x535c579`（`LevelBuilder::startLevelBuildForThisFrame` がインライン展開されている）
- **実測引数（`0x535c540..0x535c579`）**:
  - `rcx`: `LevelBuilder*`（`LevelRenderer + 0x550`、サイズ `0x5b0`）
  - `rdx`: `Vec3 const*`（`params + 0x8` のコピー: カメラ位置）
  - `r8`: `Vec3 const*`（`0x2b0(%rbp)`、同じく `params + 0x8` 由来）
  - `xmm3`: `float`（`params + 0x30`: `currentTime`）
  - 第5引数 `bool`: 呼び出し箇所が1か所のため LTCG の定数伝播により引数渡し自体が消滅

```asm
; LevelRenderer::preRenderUpdate 内の呼び出し箇所
14535c540: movq   0x338(%rbp), %rax       ; LevelRenderPreRenderUpdateParameters*
14535c547: movsd  0x8(%rax), %xmm0
14535c54c: movsd  %xmm0, 0xc0(%rbp)
14535c554: movss  0x10(%rax), %xmm0
14535c559: movss  %xmm0, 0xc8(%rbp)
14535c561: leaq   0xc0(%rbp), %rdx        ; arg2: Vec3 const&
14535c568: leaq   0x2b0(%rbp), %r8        ; arg3: Vec3 const&
14535c56f: movq   0x2f8(%rbp), %rcx       ; arg1: &levelRenderer->mLevelBuilder (LR+0x550)
14535c576: movaps %xmm6, %xmm3            ; arg4: float currentTime
14535c579: callq  0x1453344e0             ; LevelBuilder::_prepareRenderChunkRenderList
```

---

## 1. `0x53344e0` の処理内容とループ構造（質問1）

### 主要構造体オフセット（逆アセンブル検証済み）

| オブジェクト | オフセット | 型・役割 |
|---|---|---|
| `LevelRenderer` | `+0x390` | `Tick mTicks` |
| `LevelRenderer` | `+0x480` | `std::shared_ptr<LevelRendererPlayer> mLevelRendererPlayer` |
| `LevelRenderer` | `+0x490` | `std::shared_ptr<LevelRendererShadowCamera> mLevelRendererShadowCamera` |
| `LevelRenderer` | `+0x4a0` | `std::shared_ptr<LevelRendererShadowCamera> mLevelRendererCloudShadowCamera` |
| `LevelRenderer` | `+0x550` | `LevelBuilder mLevelBuilder`（埋め込み、サイズ `0x5b0`） |
| `LevelBuilder` (`this`) | `+0x10` | `bool`（Phase 4 Interlock チェック有効フラグ） |
| `LevelBuilder` | `+0x128` | `LevelRenderer*`（親への逆ポインタ = `LR+0x678`） |
| `LevelBuilder` | `+0x130..+0x140` | `std::vector<std::shared_ptr<LevelRendererCamera>> mCameras`（16B/要素） |
| `LevelBuilder` | `+0x148` | ロックフリー MPMC キュー（`SubChunkPos` 再構築要求、`0x53d8f80`/`0x53d9360`） |
| `LevelBuilder` | `+0x418..+0x430` | `std::vector<RenderChunkInstanced*>`（描画対象リスト、Phase 5 で距離ソート） |
| `LevelBuilder` | `+0x448..+0x460` | `std::vector<SubChunkPos>`（12B/要素、全カメラ可視チャンクの和集合） |
| `LevelBuilder` | `+0x460..+0x478` | `std::vector<uint8_t>`（各要素のカメラ可視ビットマスク `1 << camIdx`） |
| `LevelBuilder` | `+0x478..+0x4b8` | `std::unordered_set<SubChunkPos>`（Interlock 昇格保留セット、要素数 `+0x488`） |
| `LevelBuilder` | `+0x4b8..+0x4f8` | `std::unordered_set<SubChunkPos>`（Interlock BFS 訪問済みセット） |
| `LevelBuilder` | `+0x4f8..+0x510` | `std::vector<SubChunkPos>`（Interlock BFS スタック） |
| `LevelBuilder` | `+0x510..+0x550` | `std::unordered_set<SubChunkPos>`（昇格待ちブロックセット、要素数 `+0x520`） |
| `LevelBuilder` | `+0x568` | `uint32_t`（前回 culler 世代番号） |
| `LevelBuilder` | `+0x5a8` | `int64_t`（`steady_clock::now()` フレーム開始時刻 ns） |
| `LevelRendererCamera` | `+0x8`, `+0x10..+0x1a8` | `mChunkQueueSize`, `mTerrainChunkQueueSize[3][17]`（次フレームの `reserve` 用） |
| `LevelRendererCamera` | `+0x1a8..+0x1c0` | `std::vector<OccluderFace> mChunkOccluders`（16B/要素） |
| `LevelRendererCamera` | `+0x370` | `TerrainMaterialVariationManager mTerrainMaterialVariationManager` |
| `LevelRendererCamera` | `+0x40c` | `float`（カリング距離ベース。`0x5334db5` で `(val + 13.86f)^2` を計算） |
| `LevelRendererCamera` | `+0x5c8` | `float mAverageBrightness` |
| `LevelRendererCamera` | `+0x5d4` | `float mFarChunksDistance`（二乗して `farDistance2` として `queueChunk` へ渡す） |
| `LevelRendererCamera` | `+0x5e8` | `std::shared_ptr<GridArea<std::shared_ptr<RenderChunkInstanced>>> mViewArea` |
| `LevelRendererCamera` | `+0x664`, `+0x730` | `FrustumCuller mFrustumCuller`, `FrustumCullerType mFrustumCullerType` (`0/1/2`) |
| `LevelRendererCamera` | `+0x960` | `std::unique_ptr<ChunkRenderObjectCollection> mChunkRenderObjects` |
| `LevelRendererCamera` | `+0x990` | `int16_t mCloudHeight` |
| `LevelRendererCamera` | `+0x9a0`, `+0x9b0` | `std::shared_ptr<LevelCullerBase> mLevelCuller`, `LevelCullerType mLastCullerType` |
| `RenderChunkInstanced` | `+0x0`, `+0x4` | `float mDistanceFromCamera2`, `float mChunkBuildPriority` (XZ dist²) |
| `RenderChunkInstanced` | `+0x8` | ビットフラグ（bit0=`mCanRender`, bit2=`mHasSortedIndices`, bit3=`mNewSortData`, bit5=`mEmpty`） |
| `RenderChunkInstanced` | `+0x10`, `+0x20`, `+0x48` | `RenderChunkShared*`, `RenderChunkGeometry*`, `RangeIndices*` (ソート済み範囲配列) |
| `RenderChunkShared` | `+0x3f` | `uint8_t mVisibleCameraSet`（カメラ可視ビットマスク） |

---

### 6フェーズの処理フローと各ループ

#### Phase 0: 初期化とスタックローカル作業領域の確保（`0x5334564..0x5334d13`）
- `mCameras` (`this+0x130`) が空なら即リターン（`0x5334564..0x5334572`）。
- `steady_clock::now()` を `this+0x5a8` に記録し、`this+0x418` (`mRenderChunks`) をクリア（`0x533457e..0x5334657`）。
- **複数カメラ判定** (`0x53346fe..0x5334710`): `mCameras` のバイト長が `>= 0x11`（1要素16Bなので要素数 `>= 2`）なら `0x246(%rbp) = 1` とする。
- スタックローカルのフラットハッシュテーブル（`0x120(%rbp)`、初期8バケット、エントリ24B = `{int64 next, SubChunkPos(12B), uint8 camMask}`）を初期化（`0x53d9870`）。
- カメラ数分のスタックローカルベクタ3本を確保:
  - `0x60(%rbp)`: `std::vector<float>`（カメラごとの `(cam+0x40c + 13.86f)^2`）
  - `-0x40(%rbp)`: `std::vector<bool>`（カメラごとの `mLastCullerType != 2`）
  - `0x90(%rbp)`: `std::vector<int>`（テレメトリ用可視数）
- `mCameras[0]->mLevelCuller->vfunc+0x58()` の世代差が `> 1` なら `this+0x510` をクリア（`0x53349ce..0x5334b5a`）。`mCameras[0]->mChunkOccluders` (`+0x1a8`) をクリア（`0x5334c9c`）。

```asm
1453346fe: movq   0x138(%rdi), %rax       ; mCameras.end()
145334705: subq   0x130(%rdi), %rax       ; byte size (16 bytes per shared_ptr)
14533470c: cmpq   $0x11, %rax             ; size >= 2 cameras?
145334710: setae  0x246(%rbp)             ; hasMultipleCameras
```

#### Phase 1: カメラごとのカリング結果回収と重複排除（`0x5334d20..0x5335a38`）
- **ループ 1A（カメラ単位: `0x5334d20..0x53351f2`）**:
  - 走査コンテナ: `this+0x130..+0x138` (`mCameras`, 要素数 = VV OFF: 1 / VV ON: 2〜3)。
  - 各カメラ `camIdx` に対して `0x70` バイトの `std::function`（`<lambda_41>` = `0x53d9b80`）をヒープ確保し、`cam->mLevelCuller->vfunc+0x18(callback)`（`0x5334ee0`）を呼ぶ。
  - **`<lambda_41>` (`0x53d9b80`) の処理**（カリング済みサブチャンク配列を走査）:
    - 出力先ベクタは `hasMultipleCameras == 0` なら直接 `this+0x448`、`hasMultipleCameras == 1` なら一時ベクタ `0x200(%rbp)`。
    - `cam->mFrustumCullerType` (`+0x730`) に応じて分岐:
      - `0`: カリング結果を無条件で一括コピー（`0x53d9d56..0x53da69a`）。
      - `1`: 距離二乗チェック（`-0x40(%rbp)` のビット有効時）＋ `FrustumCuller::isBoxVisible` (`0x1999280`) または `LevelRendererCamera::cullerIsVisible` (`0x537fd30`, 半径 `13.86f ≈ 8√3`)。
      - `2`: 距離・視錐台チェックに加え、Dimension から太陽角を読み `sin/cos` を計算して**太陽方向のシャドウキャスター判定**（`0x53da930..0x53da9a4`）を追加実行。
    - オクルーダ面を `mCameras[0]->mChunkOccluders` (`+0x1a8`) に追記（`0x53da9a9..0x53dad3d`）。
- **ループ 1B（重複排除ハッシュ登録: `0x5334ef5..0x5335814`、`hasMultipleCameras == 1` 時のみ）**:
  - `0x200(%rbp)` (`tempPosVec`) の要素数の 1.5 倍でハッシュテーブル `0x120(%rbp)` をリハッシュ（`0x53d9870`）。
  - `tempPosVec` の全 `SubChunkPos`（12B）を走査し、**1バイトずつ 64-bit FNV-1a + `hash_combine`** を計算してハッシュ表に挿入、既存エントリなら `camMask |= (1 << camIdx)` を OR 更新。
- **ループ 1C（和集合書き出し: `0x5335899..0x5335a38`、`hasMultipleCameras == 1` 時のみ）**:
  - ハッシュ表の全エントリを走査し、`this+0x448`（`SubChunkPos`）と `this+0x460`（`uint8_t camMask`）へ書き出す。

```asm
; ループ1A直後: 1カメラ時は重複排除を丸ごとスキップ
145334ee0: callq  *0xa66a08a(%rip)        ; culler->vfunc+0x18(<lambda_41>)
145334ef5: cmpb   $0x1, 0x246(%rbp)       ; hasMultipleCameras?
145334efc: jne    0x14533516e             ; 1カメラならハッシュ処理を完全スキップ

; ループ1B: SubChunkPos (12B) に対するバイト単位 FNV-1a
145335220: movzbl (%r12), %eax
145335225: movabsq $-0x340d631b7bdddcdb, %r9  ; 0xCBF29CE484222325
14533522f: xorq   %r9, %rax
145335232: movabsq $0x100000001b3, %r10       ; 0x100000001B3 (FNV prime)
14533523c: imulq  %r10, %rax
```

#### Phase 2/3: チャンク解決・距離計算・ビルド/ソート投入・昇格（`0x5335b8f..0x53367cb`）
- 走査コンテナ: `this+0x448`（全カメラ可視 `SubChunkPos` の和集合、要素数 `N`）。2段のソフトウェアパイプライン（`prefetchnta` 付き）で処理する。
- **内側ループ（`mViewArea` 探索: `0x5335f40..0x5336105`）**:
  - `mCameras` を順に走査し、`cam->mViewArea` (`+0x5e8`, `GridArea`) の 3D 境界と球距離（`+1.732f`）に収まるカメラから `RenderChunkInstanced` を取得。
  - **ボトルネック箇所**: `GridArea` の要素が `std::shared_ptr<RenderChunkInstanced>` であるため、生ポインタを読むだけのために毎チャンク **`lock incl` (`0x53360be`) と直後の `lock decl` (`0x53360d2`)** を実行している。

```asm
; Phase 2/3: mViewArea からのチャンク取得時の shared_ptr アトミック増減
1453360b0: movq   0x8(%r10,%rcx), %rcx    ; shared_ptr control block
1453360b5: testq  %rcx, %rcx
1453360b8: je     0x145335f2e
1453360be: lock incl 0x8(%rcx)            ; ★ 毎チャンク atomic ref++
1453360c2: movq   (%rax), %rsi            ; RenderChunkInstanced*
1453360c5: movq   0x8(%rax), %rdi
1453360c9: testq  %rdi, %rdi
1453360cc: je     0x145335f31
1453360d2: lock decl 0x8(%rdi)            ; ★ 直後に atomic ref--
```

- **各 `RenderChunkInstanced*` に対する処理（`0x5335d4e..0x533673b`）**:
  1. `mEmpty` (bit 5 of `+0x8`) かつ `shared->mEmpty` ならスキップ。
  2. `rci->mRenderChunkShared->mVisibleCameraSet` (`+0x3f`) に `camMask`（1カメラ時は `1`、複数カメラ時は `this+0x460[i]`）を書込（`0x5335dc9`）。
  3. カメラ位置からの二乗距離を計算し、`mDistanceFromCamera2` (`+0x0`)・`mChunkBuildPriority` (`+0x4`, XZ 距離²) を更新。
  4. 再構築が必要（`mBuildState == 1`、ジオメトリ未生成または変更 tick 経過）なら MPMC キュー (`this+0x148`) へ `SubChunkPos` を投入（`0x53d8f80` + `0x53d9360`）。
  5. 透過面ソートが必要なら `LevelBuilder::scheduleChunkSort` (`0x533f560`) を呼び出す。
  6. Interlock 条件（`geom->mInterlockBitField != 0` かつ `mGuaranteedPromoteTime > now`）に該当すれば `this+0x478` に挿入（`0x53407c0`）し、この段階での昇格を保留。
  7. `mNewSortData` (bit 3 of `+0x8`) が立っていれば、`LevelRendererPlayer::notifyGeoChangedForAffectedEntities` (vfunc `+0xc8`)、**`RenderChunkInstanced::promoteSortedGeometry` (`0x792b7e0`)**、および `SubChunk+0x63` のバージョン更新（`0x533f210`）を実行。
  8. `mCanRender` (bit 0 of `+0x8`) が立っており `this+0x510` で保留されていなければ、`this+0x418` (`mRenderChunks`) に追加。
  9. `mAverageBrightness` 用の明るさ合計と件数を累積。
- ループ終了後、`this+0x448` と `this+0x460` をクリア（`0x53367cb..0x53367f9`）。

#### Phase 4: Interlock グループ解決（`0x53367f9..0x5338b7d`）
- `this+0x488`（`mInterlockPendingSet.size()`）が非0のときのみ、6近傍 BFS/DFS（`this+0x4b8`, `this+0x4f8`）で隣接チャンクとの整合を確認し、準備が揃ったグループを昇格して `this+0x418` へ追加する（チャンク静止時はスキップ）。
- **小さな無駄**: `this+0x488 == 0` であっても、`0x5338341..0x5338b78` が無条件で実行され、`mCameras` ベクタを一時コピー（全要素で `lock incl`/`lock decl`）してから `this+0x510`（通常空）をチェックし解放している。

#### Phase 5: 距離ソートとレイヤー別描画キュー投入（`0x5338b7d..0x5339304` — 最ホット区間）
1. **距離ソート（`0x5338b7d..0x5338ba2`）**:
   - デバッグフラグ `0x17c(%rbp) == 0` なら `0x53c5c10`（`std::sort`）で `this+0x418..+0x420` を `rci->mDistanceFromCamera2` 昇順（Front-to-Back）にソート。

```asm
145338b7d: cmpb   $0x0, 0x17c(%rbp)
145338b84: jne    0x145338ba3
145338b86: movq   0x418(%r14), %rcx       ; begin
145338b8d: movq   0x420(%r14), %rdx       ; end
145338b94: movq   %rdx, %r8
145338b97: subq   %rcx, %r8
145338b9a: sarq   $0x3, %r8               ; N = count
145338b9e: callq  0x1453c5c10             ; std::sort by mDistanceFromCamera2
```

2. **マテリアルバリエーション解決（`0x5338e80..0x53391b0`）**:
   - `mCameras[0]`（`LevelRendererPlayer`）の `mTerrainMaterialVariationManager` (`+0x370`) から、現在の環境（`""` / `"fog"` / `"underwater"` / `"underlava"` の組合せ）に応じた `baseVariation` とその子 `"fading"` である `fadeVariation` を、`0x5ac9770` で**フレームあたり1回**取得。
3. **チャンク別キュー投入ループ（`0x53391c0..0x5339304`）**:
   - 走査コンテナ: `this+0x418`（全 `N` チャンク）。3要素先読み（`prefetchnta`）付き。
   - **重要**: **全チャンク（シャドウ専用チャンクを含む）を常に `mCameras[0]`（`LevelRendererPlayer`）の `mChunkRenderObjects` (`+0x960`) に対して** `LevelRendererCamera::queueChunk` (`0x537dde0`) で投入している。
   - **`LevelRendererCamera::queueChunk` (`0x537dde0`) の処理**:
     - `currentTime - geom->mReadyTime` でフェード中か判定し、`fadeVariation` / `baseVariation` を選択。
     - 頂点・インデックスバッファの有効性を検査し、`ChunkRenderObjectCollection::addToChunkQueue` (`0x56733b0`) で `ChunkRenderData` を追加（バッファの `shared_ptr` 参照カウント増減を含む）。
     - `rci->mDistanceFromCamera2` と `farDistance2` を比較:
       - **遠距離 (`dist² > farDistance2`)**: `TerrainLayerLOD::Low (1)` で **10レイヤー** に対して `_addToRenderChunkQueue` (`0x537dad0`) を呼ぶ。
       - **近距離 (`dist² <= farDistance2`)**: `TerrainLayerLOD::High (0)` で **全17レイヤー**（`terrain_opaque`, `terrain_alpha`, `terrain_blend`, `terrain_deferred_water`, `terrain_ray_traced_water`, `barrier`, `light`, `structure_void`, `light_source` 等すべて）に対して `_addToRenderChunkQueue` (`0x537dad0`) を呼ぶ。
   - **`LevelRendererCamera::_addToRenderChunkQueue` (`0x537dad0`) の処理**:
     1. `RenderChunkSorter::getRangeIndices` (`0x6b0d1d0`) を呼び、`count == 0`（戻り値 `rax >> 32 == 0`）なら即リターン（`0x537db5c..0x537db68`）。
     2. `count > 0` の場合、`mCloudHeight` (`camera+0x990`) との Y 比較でバケット `0/1/2` を決定し、`rci->mRenderChunkShared->mVisibleCameraSet` (`+0x3f`) を取得（`0x537db76..0x537db99`）。
     3. **`TerrainMaterialVariationManager::getMaterial` (`0x5ac9680`)** を呼び出す（`0x537dba6`）。内部では `std::map<(layerID, lod), mce::MaterialPtr>` (`this+0x78`) の赤黒木探索を行い、`LOD=1` が見つからなければ `LOD=0` へフォールバックして**2回目の木探索**を実行する（`0x5ac96b0..0x5ac975e`）。
     4. **`RenderChunkInstanced::createLayerRenderObject` (`0x792adc0`)** を呼び出す（`0x537dbd5`）。内部で非ソート/フォールバック用インデックス範囲を得るため **`getRangeIndices` (`0x6b0d1d0`) をさらに1〜2回呼ぶ**（`0x792ae7a`, `0x792aec3`）。
     5. 生成した 40 バイトの `ChunkLayerRenderObject`（`+0x20` に `mVisibleCameraMask` を保持）を `collection->mTerrainLayerChunkQueue[bucket][layer.id]` に push する（`0x537dbda..0x537dc25`）。

```asm
; _addToRenderChunkQueue (0x537dad0) の中核: 1チャンク×最大17回呼ばれる
14537db5c: callq  0x146b0d1d0             ; RenderChunkSorter::getRangeIndices
14537db61: movq   %rax, %r12              ; (count << 32) | start
14537db64: shrq   $0x20, %rax             ; count == 0?
14537db68: je     0x14537dc2a             ; 空レイヤーはここで終了
...
14537db90: movq   0x10(%rbx), %rax        ; rci->mRenderChunkShared
14537db94: movzbl 0x3f(%rax), %r13d       ; visibleCameraMask
...
14537dba6: callq  0x145ac9680             ; TerrainMaterialVariationManager::getMaterial (std::map RB-tree)
...
14537dbd5: callq  0x14792adc0             ; RenderChunkInstanced::createLayerRenderObject (再度 getRangeIndices)
```

#### Phase 6: 集計・次フレーム予約サイズ更新・解放（`0x5339304..0x5339cf9`）
- `mCameras[0]->mAverageBrightness` (`+0x5c8`) を指数移動平均（係数 `0.1f`）で更新（`0x533931d..0x533934f`）。
- 全カメラの `mChunkQueueSize` (`+0x8`) および `mTerrainChunkQueueSize[3][17]` (`+0x10..+0x1a8`) を更新し、テレメトリ出力後、Phase 0 で確保したスタックローカルのハッシュ表とベクタ群を解放する。

---

## 2. Vibrant Visuals (VV) ON で約3倍重くなる原因（質問2）

実コードから、VV ON による約 3 倍（0.8 ms → 2.9 ms、うち `0x53344e0` が約 2.4 ms）の増加は、単一の分岐ではなく**「カメラ台数の増加（1 → 2〜3台）」が連鎖的に全フェーズの計算量を増幅する構造**によって起きていることが確認できた。

### 要因1: Deferred / VV フラグによる ShadowCamera / CloudShadowCamera の有効化
`LevelRenderer::preRenderUpdate` (`0x5359660`) の冒頭で、グローバルサービス (`0x1528c3048`) の `vfunc+0x230` を呼び出して `0x328(%rbp)` に格納し、これが `1` のときのみ `mLevelRendererShadowCamera` (`LR+0x490`) と `mLevelRendererCloudShadowCamera` (`LR+0x4a0`) の `preRenderUpdate` (`0x535f070`) を実行する。また `0x535ae90..0x535af6a` でも両カメラのカリング種別 (`[params+0x4e]`, `[params+0x4d]`) と `mFrustumCullerType` (`[params+0x4f]`) を更新する。

```asm
; LevelRenderer::preRenderUpdate: Deferred/VV フラグ判定とシャドウカメラ更新
14535a04e: movq   0x2f0(%rbp), %rcx       ; global service (0x1528c3048)
14535a055: movq   (%rcx), %rax
14535a058: movq   0x230(%rax), %rax       ; isDeferred/VV enabled?
14535a05f: callq  *0xa644f0b(%rip)
14535a065: movq   %rax, 0x328(%rbp)
...
1453597f4: cmpb   $0x0, 0x328(%rbp)       ; VV OFF なら両シャドウカメラをスキップ
1453597fb: je     0x145359889
145359808: movq   0x490(%rax), %rcx       ; mLevelRendererShadowCamera
145359822: callq  0x14535f070             ; LevelRendererShadowCamera::preRenderUpdate
...
145359869: movq   0x4a0(%rax), %rcx       ; mLevelRendererCloudShadowCamera
145359883: callq  0x14535f070             ; LevelRendererShadowCamera::preRenderUpdate
```

なお、`0x535f070` 自体も毎回 `shadowCam->mChunkRenderObjects` (`+0x960`) を破棄・`new ChunkRenderObjectCollection`（`0x500` B + 内部配列群）で再確保している（`0x535f36f..0x535f3af`）。これは `LevelRenderer::preRenderUpdate` 全体の 2.9 ms（うち `0x53344e0` が 2.4 ms、残り 0.5 ms）の一部を構成する。

### 要因2: `hasMultipleCameras` (`0x246(%rbp) == 1`) により発動する VV 専用の重複排除パス
VV OFF では `LevelBuilder::mCameras` がプレイヤーカメラ 1 台のみのため `0x246(%rbp) == 0` となる。このとき `0x53344e0` は:
- `0x5334efc` でハッシュテーブルへの挿入・リハッシュを**完全スキップ**。
- `0x53358a0` でハッシュテーブルから `this+0x448` / `this+0x460` への書き出しを**完全スキップ**。

一方、VV ON（`mCameras.size() >= 2`）では毎フレーム以下が追加発生する（`0x53344e0` の self time 8% の主要因）:
1. Phase 1 の `culler->vfunc+0x18(<lambda_41>)` が **2〜3回** 実行され、毎回 `std::function` をヒープ確保。
2. 各カメラの出力を `tempPosVec` (`0x200(%rbp)`) に溜め、ハッシュテーブルを `1.5×size` でリハッシュ（`0x53d9870`）。
3. 全カメラの全可視チャンク（重複分含む）に対して **12 バイト逐次 FNV-1a + `hash_combine` + ハッシュプローブ**（`0x5335220..0x533580e`）。
4. 統合後の全エントリを `this+0x448` と `this+0x460` へ再コピー（`0x5335899..0x5335a38`）。

### 要因3: ユニオン化による処理チャンク数 `N` の 2〜3 倍増が全下流ループに直撃
シャドウカメラは太陽方向のカスケード視錐台から影を落とすチャンクを拾うため、**プレイヤーの背後・左右・上空にあるプレイヤー視界外チャンク**が大量に和集合 `this+0x448` へ入る。しかも本エンジンはシャドウ専用キューを分離せず、**和集合の全 `N` チャンクを単一の `this+0x418` に入れ、全チャンクを `mCameras[0]->queueChunk` (`0x537dde0`) で `mCameras[0]->mChunkRenderObjects` に投入し、`ChunkLayerRenderObject::mVisibleCameraMask` (`+0x20`) で描画パス側に振り分ける設計**になっている。

その結果、`N` が 2〜3 倍になると以下がすべて線形〜 `N log N` 倍に膨らむ:
- **Phase 2/3**: `mViewArea` 探索（カメラ数分の内側ループ）＋毎チャンクの `shared_ptr` `lock incl`/`lock decl`（`0x53360be..0x53360d6`）が 2〜3 倍。
- **Phase 5 前半**: `std::sort` (`0x53c5c10`) の比較回数が `N log N` 倍。
- **Phase 5 後半（プロファイル 9.9%）**: `queueChunk` (`0x537dde0`) の呼び出し回数が 2〜3 倍 → `addToChunkQueue` (`0x56733b0`)、`_addToRenderChunkQueue` (`0x537dad0`, 近距離 17 回 / 遠距離 10 回)、`getRangeIndices` (`0x6b0d1d0`)、`getMaterial` (`0x5ac9680`, 赤黒木探索)、`createLayerRenderObject` (`0x792adc0`) のすべてが 2〜3 倍に増加。

### 要因4: VV 特有の追加カリング演算と追加レイヤー
- `cam->mFrustumCullerType == 2`（`+0x730`、`0x535ad6a`/`0x535aec2`/`0x535af64` で `[params+0x4f]` から設定）の場合、`<lambda_41>` (`0x53d9b80`) 内で太陽角 `sin/cos` を用いた追加のシャドウキャスター判定（`0x53da930..0x53da9a4`）が全チャンクに対して走る。
- VV では `terrain_deferred_water`（レイヤー ID 11）が使用されるため、水チャンクにおける `_addToRenderChunkQueue` の非空ヒット（`getMaterial` + `createLayerRenderObject`）も増える。

---

## 3. フレーム間不変部分（キャッシュ候補）と無効化条件（質問3）

### 重要な前提事実（検証済み）
1. **カリング計算本体はすでに静止時スキップされている**:
   `LevelRenderer::preRenderUpdate` (`0x535b57c..0x535bdf0`) は `mCameras` 各カメラに対して以下をチェックし、すべて閾値以内なら `culler->vfunc+0x8()`（非同期カリング再計算）を**起動しない**:
   - カメラ切替直後フラグ `0x9b1 == 1`
   - 描画距離/FOV 変化 `|0x9bc - 0x5dc| > 8.0` (`0x14efc03a4`)
   - 位置移動 `dist >= 16.0` (`0x14f084aa8`) またはサブチャンク境界跨ぎ（`floor(pos) ^ floor(lastPos) > 15`）
   - `mLastCullerType == 2`（Shadow/Directional culler）時の方向内積 `< 0.9999619f`（`0x3f7ffd81` ≈ 角度変化 `> 0.5°`）
   - `mFrustumCullerType == 2` 時の太陽角変化 `> 0.1745329 rad`（`0x14f245da0` ≈ `10°`）
   - `mLevelCuller` dirty フラグ (`0x9b2`) かつ dirty チャンク存在

2. **しかし `mChunkRenderObjects` は毎フレーム `std::move` で空になる**:
   `LevelRendererPlayer::createViewRenderObject` (`0x5391810`) が以下の通り所有権を移譲し、次フレームの `LevelRendererPlayer::preRenderUpdate` (`0x535ec03..0x535ec65`) が毎回 `new ChunkRenderObjectCollection` を作り直す。

```asm
; LevelRendererPlayer::createViewRenderObject (0x5391810) 内
1453924be: movq   0x2fc0(%rbp), %rax      ; LevelRendererPlayer*
1453924c5: movq   0x960(%rax), %rcx       ; std::unique_ptr<ChunkRenderObjectCollection>
1453924cc: movq   $0x0, 0x960(%rax)       ; ★ move により nullptr 化！
1453924d7: movq   %rcx, 0x2f70(%rbp)      ; ViewRenderObject 側へ移譲
```

したがって、キャッシュ候補は「どの条件下（静止時のみ vs カメラ移動中も含む）で不変か」と「所有権制約」で4層に分類できる。

| 層 | キャッシュ対象 | 不変となる範囲 | 無効化条件（すべて列挙） |
|---|---|---|---|
| **L1** | `TerrainMaterialVariationManager::getMaterial(layer, lod)` の結果（`MaterialPtr const*`） | **常時**（カメラ移動・回転・チャンク更新中でも不変） | 当該 `TerrainMaterialVariationManager` の破棄 (`0xa902b0`) または再構築 (`0x5ac7d80`, リソースパック切替・グラフィックモード変更時) |
| **L2** | チャンク単位の非空レイヤービットマスク（17bit）および `RangeIndices[17]` | **カメラ移動・回転中も不変**（チャンクのメッシュが更新されるまで不変） | 対象 `RenderChunkInstanced` の `promoteSortedGeometry` (`0x792b7e0`)、`mCurrentRenderChunkGeometry` (`+0x20`) または `mCurrentIndexRanges` (`+0x48`) ポインタ変化、`mHasSortedIndices` (bit 2 of `+0x8`) 変化、チャンク破棄 (`0x792ab90`) |
| **L3** | Phase 1 のマルチカメラ統合リスト（`SubChunkPos[]` + `camMask[]`）および Phase 2/3 の解決済み `RenderChunkInstanced*[]` | カメラ位置・視錐台・太陽角・各 culler 出力・チャンク配置が不変の間 | いずれかのカメラの `culler->vfunc+0x8()` 起動、culler 世代 (`vfunc+0x58()`) 変化、`mCameras` の構成/ポインタ変化、いずれかの `mFrustumCuller` / `mFrustumCullerType` / 描画距離 (`+0x40c`) / `mViewArea` (`+0x5e8`) 変化、太陽角変化（`mFrustumCullerType == 2` 時）、チャンクの `mBuildState`/`mNewSortData`/`mCanRender`/`mEmpty` 変化、Interlock 保留セット非空 (`+0x488 != 0` / `+0x520 != 0`) |
| **L4** | Phase 5 完了後の `ChunkRenderObjectCollection` 全体（`ChunkRenderData[]` + `ChunkLayerRenderObject[3][17][]`） | **完全静止フレーム**かつフェード中チャンク不在の間のみ | L3 の全条件に加え: カメラ位置変化（`mDistanceFromCamera2` ソート順や `farDistance2` 境界の変動）、`currentTime - geom->mReadyTime < fadeDuration` のチャンクが1つでも存在、バリエーション切替（`fog`/`underwater`/`underlava`）、`mCloudHeight` (`+0x990`) 変化。加えて `createViewRenderObject` で move されるため「スナップショット複製」またはレンダースレッドと整合する共有化が必須 |

---

## 4. 具体的な最適化候補（質問4）

以下は**「実プレイ（視点回転・移動中）でも効くか」「実装の安全性・保守性」「期待削減量」**の観点で優先度順に整理した候補である。

---

### 候補1: `TerrainMaterialVariationManager::getMaterial` (`0x5ac9680`) の O(1) フラット LUT キャッシュ
- **実現性**: 非常に高い（実装量 50〜100 行程度）
- **リスク**: 極めて低い
- **期待効果**: **約 0.2〜0.5 ms/frame 削減**（カメラ静止時・移動時ともに常時有効。特に VV ON でチャンク数 2〜3 倍・`terrain_deferred_water` 増加時に比例して効く）
- **フック対象 RVA と引数**:
  - `0x5ac9680` (`TerrainMaterialVariationManager::getMaterial`)
    - `rcx`: `TerrainMaterialVariationManager const* self`
    - `rdx`: `TerrainLayer const* layer`（`*(uint64_t*)rdx` が `layer.id` ∈ `[0, 16]`）
    - `r8b`: `TerrainLayerLOD lod`（`0 = High`, `1 = Low`）
    - 戻り値 `rax`: `mce::MaterialPtr const*`
  - 無効化用フック: `0xa902b0` (`TerrainMaterialVariationManager::~TerrainMaterialVariationManager`, `rcx = self`) および `0x5ac7d80`（コンストラクタ、`rcx = self`）
- **手法**:
  - `self` ポインタごとに固定長テーブル `MaterialPtr const* lut[17][2]`（34 ポインタ = 272 バイト）を保持（`self` の個数はバリエーション数個〜十数個なので、小規模オープンアドレス表またはスレッドローカル1〜4エントリ直近キャッシュで O(1)）。
  - 初回のみ元関数 `0x5ac9680` を呼んで `lut[layerId][lod]` に格納し、2回目以降は赤黒木探索（`0x5ac96b0..0x5ac975e`、フォールバック時は2回探索）を完全にバイパスする。
  - `~TerrainMaterialVariationManager` (`0xa902b0`) または再構築 (`0x5ac7d80`) で該当 `self` のエントリを無効化。
  - **追加チェック（安全性）**: `self+0x78` の `std::map` ルートノードポインタおよびノード数 (`self+0x80`) を世代キーとして同時にチェックすれば、万一コンストラクタ以外の経路でマップが書き換わっても確実にキャッシュミスさせられる。
- **安全性検証方法**:
  1. デバッグ検証モードで初回〜数千回にわたりキャッシュ戻り値と元関数戻り値のポインタ一致を `assert`。
  2. リソースパック切替・VV ON/OFF 切替・水中/溶岩中/霧切替・ワールド再入場でクラッシュやマテリアル不整合がないことを確認。

---

### 候補2: `LevelRendererCamera::queueChunk` (`0x537dde0`) の高速化（非空レイヤーマスク＋LUT直結＋重複 `getRangeIndices` 排除）
- **実現性**: 高い（`0x537dde0` 391行・`0x537dad0` 109行・`0x792adc0` 127行はすべて完全に解読済みでサイズが小さい）
- **リスク**: 低〜中（`ChunkLayerRenderObject` 40B レイアウトと `RenderChunkSorter::getRangeIndices` の特殊ケースを正確に維持する必要あり）
- **期待効果**: **約 0.5〜0.8 ms/frame 削減**（プロファイル上の `0x537dde0 -> 0x537dad0` 9.9% ≈ 1.25 ms のうち 40〜65% 削減を見込む。**カメラ移動・回転中も常時有効**。候補1を内包可能）
- **フック対象 RVA と引数**:
  - **`0x537dde0` (`LevelRendererCamera::queueChunk`)**:
    - `rcx`: `LevelRendererCamera* self`
    - `rdx`: `ChunkRenderObjectCollection* collection`
    - `r8`: `RenderChunkInstanced const* rci`
    - `xmm3`: `float farDistance2`
    - `[rsp+0x28]`（関数内 `0xe0(%rsp)`）: `float currentTime`
    - `[rsp+0x30]`（関数内 `0xe8(%rsp)`）: `TerrainMaterialVariationManager const* baseVariation`
    - `[rsp+0x38]`（関数内 `0xf0(%rsp)`）: `TerrainMaterialVariationManager const* fadeVariation`
  - （より局所的にやる場合の代替フック先: `0x537dad0` `_addToRenderChunkQueue` — 引数 `rcx=camera, rdx=collection, r8=varMgr, r9=layer, [rsp+0x28]=lod, [rsp+0x30]=rci, [rsp+0x38]=chunkRenderDataPtr, [rsp+0x40]=chunkPos`。ただし 1 チャンクあたり 10〜17 回の呼び出しオーバーヘッド自体は `0x537dde0` フックでしか消せない。）
- **手法**:
  1. **空レイヤー 10〜17 回の無条件呼び出し撤廃**:
     - 通常チャンクは全 17 レイヤーのうち 1〜4 レイヤー（例: `terrain_opaque`、`terrain_alpha`、`terrain_blend`、`terrain_deferred_water`）しか非空でないにもかかわらず、現状は近距離チャンクすべてに `barrier`/`light`/`structure_void`/`light_source`/`*_shifts`/`ray_traced_water` を含む **17 回の `_addToRenderChunkQueue` 呼び出し（各回スタックフレーム構築＋`__security_cookie`＋`getRangeIndices` 呼び出し）** を行っている。
     - `RenderChunkInstanced` ごとに `(geomPtr, sortedRangesPtr, hasSortedFlag, lod)` をキーにした非空レイヤー 17-bit ビットマスク（および `RangeIndices[17]`）をキャッシュ、あるいはインライン展開した単一パスで `geom+0xf0` (`RangeIndices` 配列) の非ゼロ要素だけを処理する。
  2. **候補1のフラット LUT を直結**: `getMaterial` の関数呼び出しと赤黒木探索を配列1回参照に置換。
  3. **重複 `getRangeIndices` 呼び出しの排除**: 現状 `_addToRenderChunkQueue` (`0x537dad0`) が `getRangeIndices` を1回呼んだ直後、`createLayerRenderObject` (`0x792adc0`) が同じ `geom+0xf0` / `rci+0x48` に対してさらに 1〜2 回 `getRangeIndices` を呼んでいる（`0x792ae7a`, `0x792aec3`）。これを1回の参照結果から直接 40 バイトの `ChunkLayerRenderObject` を組み立てる形に統合する。
  4. **未検証の追加余地（要調査）**: シャドウ専用チャンク（`rci->mRenderChunkShared->mVisibleCameraSet & 1 == 0`）に対し、影を落とさないレイヤー（`barrier`/`light`/`structure_void`/`portal_base` 等）をスキップできる可能性がある。ただし**影パス側で `mVisibleCameraMask` をどのレイヤーで消費しているかは未確認**のため、先に描画側の参照箇所を確認してから判断すべき（推測で削ると影欠けリスクあり）。
- **安全性検証方法**:
  1. 検証ビルドで、最適化版とオリジナル `0x537dde0` の出力先 `ChunkRenderObjectCollection`（`mTerrainLayerChunkQueue[3][17]` の各ベクタ長・全 40B エントリのバイト列）をフレーム単位でビット完全一致比較する（A/B シャドウ検証）。
  2. 透過ブロック（水・氷・ステンドグラス・葉）、バリア/ライトブロック、フェードイン中の遠方チャンク、雲の上下（`mCloudHeight` 跨ぎ）で一致を確認。

---

### 候補3: `0x53344e0` 内部の Phase 1 重複排除・Phase 2/3 `mViewArea` 参照・Phase 5 ソートの高速化
- **実現性**: 中（`0x53344e0` は 24 KB と大きいが、コード量の大半は例外ハンドラ・テレメトリ・Phase 4 Interlock BFS・インライン展開された `std::vector`/`unordered_set` 操作。Phase 1〜3 と Phase 5 の本質ロジックは明確に分離できる）
- **リスク**: 中（Interlock Phase 4、MPMC キュー、`LevelRendererLockbox` のスレッド安全性、バージョン更新時のオフセット追従リスク）
- **期待効果**: **約 0.4〜0.8 ms/frame 削減**（`0x53344e0` の self time 8% ≈ 1.0 ms の大部分が対象。**カメラ移動・回転中も常時有効**。候補2と合わせれば合計 **1.0〜1.5 ms/frame** 削減が見込める）
- **フック対象 RVA と引数**:
  - `0x53344e0` (`LevelBuilder::_prepareRenderChunkRenderList`)
    - `rcx`: `LevelBuilder* self`（`LevelRenderer + 0x550`）
    - `rdx`: `Vec3 const* camPos`
    - `r8`: `Vec3 const* playerPos`
    - `xmm3`: `float currentTime`
- **具体的な改善ポイント**:
  1. **Phase 1 重複排除の空間配列化（または再利用フラットハッシュ表）**:
     - 現状は毎フレーム `0x120(%rbp)` のハッシュ表をヒープ確保・リハッシュし、全カメラの全可視 `SubChunkPos` に1バイトずつの FNV-1a を回している。
     - カメラの `mViewArea` は有限の 3D グリッド（`GridArea` の `min..max`、`side × side × height`）であるため、範囲内の `SubChunkPos` を 1D インデックス化して **`uint8_t maskGrid[]`（フレームごとに触ったインデックスだけ 0 クリアする sparse set 方式）** に OR すれば、**ハッシュ計算・リハッシュ・ヒープ確保がすべてゼロ**になる。範囲外だけフォールバックすれば完全に等価。
  2. **Phase 2/3 の `mViewArea` 参照における `shared_ptr` アトミック増減 (`lock incl`/`lock decl`) の排除**:
     - `0x53360be..0x53360d6` で全 `N` チャンクに対して毎フレーム実行されている `lock incl`/`lock decl` は、`mViewArea` 内の `std::shared_ptr<RenderChunkInstanced>` から生ポインタを読むだけのために発生している。メインスレッド上で `mViewArea` が変更されない区間（`0x53344e0` 実行中）では `ptr = slot.get()` の直接読み出しで十分であり、数千回の `LOCK` バス/キャッシュライン同期を削減できる（ただし別スレッドが `mViewArea` のスロットを書き換える可能性がないか、事前に `GridArea` のロック契約を確認すること）。
  3. **Phase 4 末尾の不要な `mCameras` コピー排除**:
     - `this+0x488 == 0` かつ `this+0x520 == 0`（定常時）に `0x5338341..0x5338b78` が行う `mCameras` 一時コピー（`lock incl`/`lock decl` 付き）をスキップ。
  4. **Phase 5 の `std::sort` (`0x53c5c10`) の高速化**:
     - キーの `mDistanceFromCamera2` は非負 `float` であるため、IEEE 754 ビット列をそのまま `uint32_t` として扱っても大小関係が完全に保存される。`N` が数千を超える VV 環境では、11-bit × 2 パス（または 8-bit × 4 パス）の基数ソート＋再利用バッファにより、`std::sort` の比較分岐ミスを大幅に削減できる。
- **安全性検証方法**:
  1. Phase 1 置換後、出力 `this+0x448` と `this+0x460` の集合（`(SubChunkPos, camMask)` ペア集合）がオリジナル実装と完全一致することを検証。
  2. チャンク読み込み直後・ブロック破壊/設置（Interlock 発火時）・ディメンション移動・描画距離変更時のストレステストで UAF やクラッシュがないことを確認。

---

### 候補4: 静止フレーム向けの `ChunkRenderObjectCollection` / Phase 1〜3 キャッシュ
- **実現性**: 中
- **リスク**: 中〜高（無効化漏れによるチャンク欠け・フェード停止・影の固着、および `unique_ptr` move に伴う寿命管理ミス）
- **期待効果**: 静止フレームでは **1.5〜2.0 ms/frame 削減**、ただし **視点回転・移動中は 0 ms**
- **フック対象 RVA と引数**:
  - `0x53344e0` (`LevelBuilder::_prepareRenderChunkRenderList`)
  - （L4 フルキャッシュを行う場合）`0x535e960` (`LevelRendererPlayer::preRenderUpdate`) および `0x5391810` (`LevelRendererPlayer::createViewRenderObject`)
- **設計上の注意点**:
  - `0x53924c5..0x53924cc` で `player->mChunkRenderObjects` が `ViewRenderObject` へ move されるため、`0x53344e0` を単純にリターンする実装は**動作しない（描画が空になる）**。
  - 実現するなら以下のいずれか:
    - **ハイブリッド案（推奨）**: Phase 1〜3 の解決結果（`mRenderChunks` + `camMask`）だけを L3 キャッシュし、Phase 5（候補2で高速化済み `queueChunk`）だけを実行する。これなら `ChunkRenderObjectCollection` の所有権モデルに触れずに済む。
    - **フルキャッシュ案**: 構築済み `ChunkRenderObjectCollection` の内容を保持しておき、静止フレームでは `mChunkRenderObjects` へ浅いコピー（`ChunkLayerRenderObject` の `memcpy` + `ChunkRenderData` の `shared_ptr` コピー）を行う。ただしフェード中チャンク（`currentTime - mReadyTime < fadeDuration`）が存在する間は必ず無効化が必要。
- **安全性検証方法**:
  - 静止状態でのブロック設置/破壊（遠方レッドストーン回路・水流・ピストン）、時刻経過による太陽移動、水中出入り、チャット/GUI 操作時に即座にキャッシュが無効化され描画が追従することを確認。

---

### 候補5: `LevelRendererShadowCamera::preRenderUpdate` (`0x535f070`) の未使用 `ChunkRenderObjectCollection` 確保の削減
- **実現性**: 高（事前確認1件あり）
- **リスク**: 低〜中（他経路で `shadowCam->mChunkRenderObjects` を参照していないことの最終確認が前提）
- **期待効果**: **約 0.05〜0.15 ms/frame 削減**（ヒープ確保/破棄の回数削減）
- **フック対象 RVA と引数**:
  - `0x535f070` (`LevelRendererShadowCamera::preRenderUpdate`: `rcx=shadowCam`, `rdx=screenCtx`, `r8=params`)
- **根拠**: `0x53344e0` の Phase 5 は `mCameras[0]`（`LevelRendererPlayer`）にのみ `queueChunk` を呼んでおり、シャドウカメラの `mChunkRenderObjects` (`+0x960`) には何も投入していないにもかかわらず、`0x535f070` (`0x535f36f..0x535f3af`) は毎フレーム `mChunkRenderObjects` を破棄して `0x500` B（+ 内部 52 ベクタの予約メモリ）を再確保している。

---

## 5. 検証済み事実と推測・見積もりの明確な分離

### 実コード（逆アセンブル・PE定数・RTTI）で検証済みの事実
- `0x53344e0` の関数名は `LevelBuilder::_prepareRenderChunkRenderList` であり、`LevelRenderer::preRenderUpdate` (`0x5359660`) の `0x535c579` からフレームあたり1回呼ばれる。
- `0x53346fe..0x5334710` で `mCameras.size() >= 2` を判定して `0x246(%rbp)` に格納し、`0x5334ef5..0x5334efc` および `0x5335899..0x53358a0` で1カメラ時のハッシュ重複排除パスを完全スキップしている。
- `0x5335220..0x533580e` が `SubChunkPos` 12 バイトに対する1バイト単位の FNV-1a ハッシュ＋プローブを実行している。
- `0x53360be..0x53360d6` が `mViewArea` 参照ごとに `shared_ptr` 参照カウントの `lock incl` と直後の `lock decl` を実行している。
- `0x53391c0..0x5339304` が全カメラの和集合チャンクすべてを `mCameras[0]` に対してのみ `LevelRendererCamera::queueChunk` (`0x537dde0`) で投入し、可視カメラ集合は `RenderChunkShared::mVisibleCameraSet` (`+0x3f`) → `ChunkLayerRenderObject::mVisibleCameraMask` (`+0x20`) に転写している。
- `0x537dde0` は遠距離で 10 回・近距離で 17 回 `_addToRenderChunkQueue` (`0x537dad0`) を無条件に呼び出し、`_addToRenderChunkQueue` は非空レイヤーごとに `TerrainMaterialVariationManager::getMaterial` (`0x5ac9680`, `std::map` 赤黒木探索、LOD=1 失敗時は 2 回探索) と `createLayerRenderObject` (`0x792adc0`, 内部で `getRangeIndices` をさらに 1〜2 回実行) を呼んでいる。
- `LevelRenderer::preRenderUpdate` の `0x53597f4..0x5359888` で `0x328(%rbp)`（サービス `0x1528c3048` の `vfunc+0x230`）に応じて `mLevelRendererShadowCamera` (`+0x490`) と `mLevelRendererCloudShadowCamera` (`+0x4a0`) の `preRenderUpdate` (`0x535f070`) を呼んでいる。
- `LevelRenderer::preRenderUpdate` の `0x535b57c..0x535bdf0` がカメラ移動/回転/太陽角/FOV の閾値チェックにより、静止フレームでは `culler->vfunc+0x8()` の再実行を既にスキップしている。
- `LevelRendererPlayer::createViewRenderObject` (`0x53924c5..0x53924cc`) が `player->mChunkRenderObjects` (`+0x960`) を `ViewRenderObject` へ `std::move` し、`+0x960` を `nullptr` にリセットしている。

### 推測・未検証事項（実装前に確認が必要な点）
- **期待削減量（ms 数値）**: 静的解析とプロファイル比率（`0x53344e0` 全体 2.4 ms、self time 8% ≈ 1.0 ms、`0x537dde0->0x537dad0` 9.9% ≈ 1.25 ms）に基づく見積もりであり、実機プロファイリングによる実測確認が必要。
- **VV ON 時の正確な `mCameras.size()` と和集合チャンク倍率**: `LevelRenderer` に `mLevelRendererPlayer` (`+0x480`)、`mLevelRendererShadowCamera` (`+0x490`)、`mLevelRendererCloudShadowCamera` (`+0x4a0`) の3スロットが存在することは確認済みだが、VV のプリセット設定（雲影 ON/OFF 等）によって実行時の `mCameras.size()` が 2 になるか 3 になるか、また実際の `N` の増加倍率（2x〜3x 見積もり）は実機計測で確認が必要。
- **影パス側のレイヤー消費範囲**: シャドウ専用チャンク (`visibleCameraMask & 1 == 0`) について、レンダラ側が `ChunkLayerRenderObject` のどのレイヤーを影描画に使用しているかは未確認（候補2でシャドウ専用チャンクの特定レイヤーを間引く場合は、描画コマンド生成側 `framebuilderInsertTerrainCommandsForChunks` 等の確認が必須）。
- **`GridArea` (`mViewArea`) のスレッド契約**: 候補3で `lock incl`/`lock decl` を省く前に、ワーカースレッドが `0x53344e0` 実行中に `mViewArea` の `shared_ptr` スロット自体を書き換え（`reset`/`swap`）しないことを `LevelRendererLockbox` 周辺で確認する必要がある。
- **`LevelRendererShadowCamera::mChunkRenderObjects` (`+0x960`) の参照有無**: `0x53344e0` からは投入されていないことを確認済みだが、他関数（影専用パス等）が `shadowCam+0x960` を参照していないかの最終確認が候補5実装前に必要。

---

## 推奨実装ロードマップ

1. **Step 1（最小・即効・リスク極小）**: 候補1（`0x5ac9680` `getMaterial` O(1) LUT 化）を実装し、実機でフレーム時間変化を計測。
2. **Step 2（最大ROI・移動中も有効）**: 候補2（`0x537dde0` `queueChunk` の非空レイヤー走査化＋LUT直結＋重複 `getRangeIndices` 排除）を実装し、シャドウ A/B 一致検証後に本適用。
3. **Step 3（`0x53344e0` self time 削減）**: Step 2 後のプロファイルで Phase 1 重複排除と Phase 2/3 `mViewArea` アトミック増減が支配的に残っていれば、候補3（空間マスク配列による重複排除＋`mViewArea` 最適化＋基数ソート）へ進む。
