# Strontium 作業メモ

- 目的: Sodium 相当の「クライアント専用・サーバー非依存」軽量化 Mod（LeviLamina Client 26.60.x / Bedrock 1.26.60.05）。画質とゲーム挙動の維持、外部サーバーでの動作が条件。
- 名称: 仮称 Strontium（元素名。Sodium 等の既存名を避けた）。コマンド `/stro`・`/strontium`（`.` 接頭辞も可、サーバーへは送らない）。
- 対象インスタンス: `%LOCALAPPDATA%\LeviLauncher\Instances\マイ1.26.60.05インスタンス\mods\Strontium`
- Git: `Strontium/` 単体リポジトリ（未公開）。
- ビルド: PowerShell から `xmake f -p windows -a x64 -m release --with_mod=y -y` → `xmake build Strontium`。Git Bash から xmake を叩くと msys 扱いになり entt のインストールに失敗する。単体テストは `--with_mod=n` で `strontium_tests`。

## 調査結果（2026-11-30、SDK 26.60.8 ヘッダー）

| 候補 | フック先（MCAPI） | 判断 |
| --- | --- | --- |
| エンティティ描画 | `ActorRenderDispatcher::render`（6 引数・3 引数） | 採用。距離・遮蔽カリング |
| ワールド描画パスの識別 | `LevelRendererCamera::$render` に渡る `BaseActorRenderContext` | 採用。同じコンテキストの描画だけを対象にし、UI のペーパードール・取引画面・影パス等は素通し |
| ブロックエンティティ | `BlockActorRenderDispatcher::render`（11 引数、worldPos あり） | 採用。`std::optional<dragon::RenderMetadata>`（64B、SDK では不完全型）は隠しポインタ渡しのスロットを素通しで転送。optional が空のときだけ省略（中身があると呼び出し先が破棄するため省略不可）|
| パーティクル | `ParticleSystem::ParticleEmitterActual::$extractForRendering` | 採用。tick は止めず描画抽出のみ省略 |
| 遮蔽物判定 | `BlockType::mIsOpaqueFullBlock` | 採用。不透明フルブロックのみ遮蔽物 |
| 名前タグ | `$extractNameTags` は MCNAPI | 不可（シンボルなし） |
| 視錐台 | `LevelRendererCamera::cullerIsVisible` | 見送り。バニラが既に行っている可能性が高い |
| チャンク描画・RenderDragon 本体 | 非公開 | 不可。ここが Java Sodium との最大の差 |

- 遮蔽判定のレイは描画スレッド＝`MinecraftGame::$update` のスレッドでのみ実行（別スレッドなら距離判定のみ）。
- 予算超過・不明時は常に「描画する」側に倒す。隠れた対象は毎フレーム再判定、見えている対象は N フレームごと。

## 効果の見込み（未計測）

- 効果が出るのはエンティティやブロックエンティティが多い場面（Mob トラップ、大量のドロップ、チェスト倉庫、看板の多いロビー）。何もない地形ではほぼ変わらない。
- 計測手段: `/stro stats`（1 秒あたりの対象数・カリング数・判定コスト・推定削減時間）、`/stro bench [秒]`（同じ場所で OFF→ON の平均 FPS と 1% low を比較）。

## 既知の制限

- 影（Vibrant Visuals 等）を同じ描画コンテキストで描いている場合、遮蔽で省いたエンティティの影も消える可能性がある。影カメラ（`LevelRendererShadowCamera`）は `LevelRendererCamera` の派生ではないため別パスなら対象外になるが、実機で未確認。
- 遮蔽判定は「カメラ側の面に 0.9 ブロック間隔で打った点へのレイがすべて遮られたら隠れている」とみなす近似。点が 128 を超える大きな対象は判定せず描画する。

## 記録

- 2026-11-30: 初版。`strontium_tests` 95 件成功。DLL ビルド成功。
- 2026-11-30: GPT（gpt-6.2-sol）の初見レビュー 12 件を反映。`dragon::RenderMetadata` は SDK に完全な定義があったので実型の値渡しに変更（ダミー型と生スロット転送を廃止）、描画判定をゲームスレッドに限定、パーティクルのカメラを一括スナップショット化しエミッター AABB で距離判定、ブロックエンティティは `isPermanentlyRendered`/`getAABB` を考慮、DDA の角の同時交差を可視側に修正、箱のサンプリングを面の格子に変更、無効化時の inFlight 計数を detour 全体に拡大、設定公開前に所有権を確保、再読込失敗時は直前の設定を保持、ベンチは OFF 時の開始を拒否し設定変更で中止、電力設定は自分が変えたときだけ戻す。`strontium_tests` 102 件成功、DLL ビルド成功（警告なし）。
- 配置: 上記インスタンスへ新規配置。SHA-256 `9C4BE35A38D8CDC2F486386D6B4D3BB58DC05AE9FD0DF5AAECAA61F728F1F8C2` でビルド成果物と一致。初回なのでバックアップ対象なし。起動ログ・ゲーム内確認は未実施。

## 2026-11-30 実機 1 回目（DLL 9C4BE35A…）

- 読み込み成功。ブロックエンティティはワールド描画パスで判定されている（3 件、他パス 0）。
- エンティティは「ワールド描画で判定 1／フレーム、遮蔽で省略 1」（壁越しの 1 体を省けた）。1 体あたりの描画は約 96〜106 µs。
- ベンチ: 省略対象がほぼない場面で OFF 49.7 / ON 48.6 FPS、前回は +6.2%。どちらも誤差の範囲。
- 推定: 多くの Mob は `ActorRenderDispatcher::render` を通らない新しいデータ駆動描画（SDK の `renderer/actor/v2`）で描かれる。v2 側に MCAPI の個別描画関数はない。
- 対応: `LevelRendererCamera::$queueRenderEntities`（MCAPI）の直後に `mActorRenderQueue`（`brstd::flat_map<not_null<Actor*>, ShadowContext>`）を走査し、省く対象を `FullDraw` → `ShadowOnly` に書き換える。要素数は変えず、影は残る。キーと値の要素数が食い違ったら、そのセッション中はキューへの書き換えを止める。こちらで書き換えた対象は毎フレーム再判定して戻す（キューが持ち越される実装でも消えたままにならない）。
- 診断: `/stro stats` に「周囲 64 ブロック内に読み込まれているエンティティ数」とキューの集計を追加。
- ビルド成功（警告なし）、テスト 102 件成功。DLL SHA-256 `CE4D79F1FE83FF56FD275A3F1F084D46F0355F79AC52944DCB841F7E94A0F80A`。2026-11-30 23:50 に配置（SHA-256 一致、差し替え前の 6D432630… は `mod-backups\Strontium-20261130-235012`）。前回の起動ログは読み込みから無効化までエラーなし。

## 2026-11-30 DeepSeek レビュー反映と配置 2 回目

- 反映: 無効化時は「判定を止める → 実行中の呼び出しが終わるのを待つ → フック解除 → 再度待つ」の順にした（解除前に待機）。ベンチの開始と中止はゲームスレッドで実行。座標が ±1e9 を超える対象は判定しない。予算切れになった対象は同じフレーム内で再判定しない。型が不正な config.json は書き換えない。
- 見送り: 分割画面（Windows 版では使えない）。名前タグが残る件（バニラでも壁越しに見える仕様）。
- テスト 108 件成功。DLL ビルド成功（警告なし）。
- 配置: SHA-256 `6D432630CA4BF1B865952A0214098081E4634E78E3586DC44C328199947596A8` でビルド成果物と一致。差し替え前の DLL（`9C4BE35A…`）は `mod-backups\Strontium-20261130-224630`。
- 前回の起動ログ（DLL 9C4BE35A…）: 読み込み、有効化、無効化までエラーなし。ベンチは +6.2%、+335.6%（OFF 18.0 / ON 78.3）、−2.2% と大きくばらつき、計測中にカメラや状況が変わったとみられる。効果の根拠にはしない。

## 2026-11-30 実機 2 回目（DLL 6D432630…）

- キュー経由の判定は機能している。見通しの良い向き: 判定 97 体／遮蔽で省略 8.8、判定コスト 0.14 ms。壁越し: 判定 94.8／省略 52.4、判定コスト 0.43 ms。読み込み済みエンティティ 98〜99 体。予算超過 0 回。
- Mob が遅れて描画される現象はない（ユーザー確認済み）。
- 壁越しでのベンチ: OFF 55.3 → ON 56.8 FPS（+2.7%）、1% low 36.3 → 43.2。本体の半分以上を省いても平均 FPS はほとんど伸びない。
- 次の調査: フレーム時間の内訳を `/stro stats` に追加した（ゲーム更新 `MinecraftGame::update`、その中のワールド描画、エンティティキュー構築、更新外の時間）。あわせて、こちらが書き換えたキュー要素が次フレームに持ち越されるかも数える（持ち越されないなら、キューから外す方式に切り替えても安全）。DLL SHA-256 `FE27BEBEA320FDC8A02B9B6EB87D17E1CF994E25F9C319965C1112C6806F9EA0`。2026-11-30 23:50 に配置（SHA-256 一致、差し替え前の 6D432630… は `mod-backups\Strontium-20261130-235012`）。前回の起動ログは読み込みから無効化までエラーなし。

## 2026-12-01 実機 3 回目（DLL FE27BEBE…）

- `/stro stats`（チャット入力中の直前 1 秒）: 170 FPS、1 フレーム 5.88 ms = ゲーム更新 5.53 ms（ワールド描画 2.49、エンティティキュー作成 0.08）+ 更新外 0.36 ms。キュー持ち越し 0（毎フレーム作り直されている）。壁越しで 95.1 体中 51.8 体を遮蔽で省略。
- チャットを閉じた通常プレイのベンチは 55 FPS 前後。チャット入力中は 170 FPS なので、通常プレイ中だけ約 12 ms/フレームの処理が加わっている。ワールド描画は全体で 2.5 ms 程度なので、エンティティを完全に省いても大きな FPS 向上にはならない。
- 疑い: 通常プレイ中だけ動く処理（HUD などの UI 描画、HUD 系 Mod、Present フックの MotionBlur など）。
- 対応: `/stro stats` を「3 秒後に、チャットを閉じた状態の直前 1 秒を表示」に変更。更新処理の内訳に「rest」（ワールド描画とキュー作成以外の時間）を追加。DLL SHA-256 `EA6587725E94F5F00C1DA7CE77D3279A0CEAE7B3225BE30CC7BCCF3A4141CED8`。2026-11-30 23:55 に配置（SHA-256 一致、差し替え前の FE27BEBE… は `mod-backups\Strontium-20261130-235501`）。前回の起動ログは読み込みから無効化までエラーなし。

## 2026-12-01 実機 4 回目（DLL EA658772…、通常プレイ中の内訳）

- 壁越し（MotionBlur 有効）: 60 FPS、1 フレーム 16.69 ms = 更新 16.60（ワールド描画 2.62、キュー 0.11、残り 13.87）+ 更新外 0.09。105 体中 55.5 体を遮蔽で省略。
- MotionBlur 無効（`/mblur off`、同じ場所。ただし Mob が移動・デスポーンし 34 体）: 103 FPS、9.69 ms = 更新 9.61（ワールド描画 1.43、キュー 0.06、残り 8.12）+ 更新外 0.08。
- 解釈: 「残り」は Present（GPU 待ちを含む）、UI/HUD、他 Mod の処理。ワールド描画の CPU 時間は 1.4〜2.6 ms しかないので、エンティティを省いて縮められる上限は小さい。チャット入力中は残りが約 3 ms だったので、HUD 表示中だけ動く処理（`hud_screen` のときだけ動く HUD 系 Mod など）がおよそ 5 ms 以上かかっている可能性がある。MotionBlur の Present フックは 3 スロットのリングで、GPU が 3 フレーム遅れたときだけ待つ。同じ場所の比較で、MotionBlur を切ると 1 フレームが 7.0 ms 短くなる（残り −5.75 ms、ワールド描画 −1.2 ms は Mob 数の減少による）。GPU の全画面合成のコストが主因とみられる。
- 結論: この環境で FPS を決めているのは Strontium の対象（ワールド内のエンティティ描画）ではなく、GPU、Present、他 Mod の HUD 処理。

## 2026-12-01 内訳の細分化と「キューから外す」モード

- MotionBlur の軽量化は別スレッドで進行中（ユーザー作業）。
- 計測専用フックを追加（`ProfileHooks.cpp`、優先度 Highest、失敗しても無視）: `ClientInstance::$update`（ゲームロジック）、`GameRenderer::renderCurrentFrame`（描画全体）、`ScreenView::render`（UI 画面）、`MinecraftGame::endFrame`。`/stro stats` に「Inside: …」の行を追加。
- `entityCulling.removeFromQueue`（既定 false）: 省く対象を ShadowOnly にする代わりに、キーと値のベクタを同時に詰めてキューから外す。影も消えるが処理は減る。キューが毎フレーム作り直されること（持ち越し 0）を実機で確認済みなので、外した要素が戻らなくなることはない。ModMenuBE に項目追加。
- テスト 108 件成功、DLL ビルド成功（警告なし）。SHA-256 `97F303D4DE1F0366EF0A98FEFD00F90AAFD42E1D92185501E3C3D664DDD333BF`。2026-12-01 00:22 に配置（SHA-256 一致、差し替え前の EA658772… は `mod-backups\Strontium-20261201-002253`）。`removeFromQueue` は次回起動時に config.json へ自動追記される。

## 2026-12-01 実機 5 回目（DLL 97F303D4…）

- MotionBlur あり: 46 FPS、21.60 ms = 更新 21.48（ワールド描画 3.38、キュー 0.11）、内訳はゲームロジック 1.31、描画全体 15.54（UI 画面 10.15）、フレーム終了処理 3.86。
- MotionBlur なし: 55 FPS、18.29 ms、ゲームロジック 0.94、描画全体 13.33（UI 画面 8.73）、フレーム終了処理 3.27。
- ベンチ（MotionBlur なし、ShadowOnly）: OFF 55.1 → ON 53.1 FPS（−3.6%、誤差の範囲）。遮蔽で省略 41.7〜44.1／約 76 体。
- 結論: フレームの最大の負担は UI 画面の描画（8.7〜10.2 ms）。ワールド描画は約 3 ms で、エンティティを省いても FPS はほとんど変わらない。
- ModMenuBE はインスタンスに入っていない。`removeFromQueue` はインスタンスの config.json を直接 true に変更（ホットリロード、ユーザーのベンチ用）。
- 追加の計測: UI の関数（ScreenView::render、TextComponent::$render、SpriteComponent::render、InventoryItemRenderer::$render、HudCursorRenderer::$render）を最外側（Highest）と最内側（Lowest）の 2 重フックで計測し、他 Mod のフックが上乗せしている時間を出す。DLL SHA-256 `C1A45A83F18314BF5979DFD684E3A281CD3C368ACFFD28E93226D33EFBDECF0B`。ゲーム起動中のため未配置。
- `removeFromQueue: true` のベンチ（MotionBlur なし）: OFF 48.3 → ON 35.4 FPS（−26.7%）。キューから外すと、ゲーム側が毎フレーム描画データを作り直すとみられ、かえって大幅に遅くなる。機能ごと削除し、インスタンスの設定は false に戻した（残ったキーは無視される）。ShadowOnly 方式のみ残す。
- 配置: UI 計測入り・removeFromQueue 削除版。テスト 108 件成功、ビルド成功（警告なし）。SHA-256 `80E0B45C67134E71758AF2625CF8CC28DE15467245C132A9AF32476AAAFFCBD1` で一致。差し替え前の 97F303D4… は `mod-backups\Strontium-20261201-003158`。

## 2026-12-01 実機 6 回目（DLL 80E0B45C…、MotionBlur なし）

- 58 FPS、17.19 ms。UI 画面 8.52 ms のうち `ScreenView::render` のバニラ本体は 0.52 ms、他 Mod 分が 8.00 ms。TextComponent / SpriteComponent / InventoryItemRenderer / HudCursorRenderer はどれも 0.05 ms 未満。
- LeviLamina の `BeforeUIRenderEvent` / `AfterUIRenderEvent` は `ScreenView::render` から発行される。インスタンスで購読している Mod: CameraOverhaul, ChatHeads, CombatFeed, HitDisplay, HotbarKeyLabels, ImmersiveHotbar, JavaChat, LightweightHud, LootBeams, MercuryUI, Neat, PearlTrajectory, RadialCommandMod, SoundRadar（DLL の文字列で確認）。
- 対応: `/stro uiprofile` を追加。2 秒後から 5 秒間、UI 描画イベントの各リスナーを計時用ラッパーに差し替え（ラッパーを追加してから元を外し、戻すときは元を追加してからラッパーを外す。元のリスナー ID は変わらないので順序も戻る）、Mod 名・イベント・優先度ごとの ms/frame を上位 10 件表示しログにも残す。Strontium 無効化時は元に戻す。テスト 109 件成功、DLL SHA-256 `DECF7592D3384061C0C27AE17E548EDD8C972420EE92057BA4197F857AEBFD30`。2026-12-01 00:44 に配置（SHA-256 一致、差し替え前の 80E0B45C… は `mod-backups\Strontium-20261201-004436`）。

## 2026-12-01 `/stro uiprofile` の結果（DLL DECF7592…、MotionBlur なし）

- UI リスナー合計 8.50 ms/frame（268 フレーム）。SoundRadar（After, Low）7.19 ms、LightweightHud 0.99 ms、HotbarKeyLabels 0.08、RadialCommandMod 0.05、ImmersiveHotbar 0.04、JavaChat 0.03、MercuryUI 0.03、CombatFeed 0.01。各 4 回/フレーム（hud_screen 以外は早期 return）。
- SoundRadar のコード（`SoundRadar/src/mod/Mod.cpp` の `render`）を確認: マーカーがあると点線リング（`drawBaseRing`、半径に比例して 24〜数百個の `fillRectangle`）、マーカーごとの円盤（`fillDisc` 1 個あたり約 16 本 ×2）、三角（12 本）を毎フレーム個別の `fillRectangle` で描いている。描画コマンド数が多いことが主因とみられる（推定、未計測）。
- 結論: この環境のフレーム（約 17 ms）の最大要因は SoundRadar の HUD 描画（約 7 ms）と MotionBlur（約 5〜6 ms）。Strontium の対象（ワールド描画 約 3 ms）は小さい。SoundRadar の軽量化は別リポジトリ・別スレッドで扱う。
- SoundRadar の軽量化はユーザーが別途依頼済み。
- 表示処理（Present）にフックしている Mod: MotionBlur、ImpactPulse、arke、playback（DLL の文字列で確認）。ImpactPulse は衝撃演出がないときは早期 return し、初回だけ D3D12 を準備する（毎フレームの負担は小さいとみられる）。arke・playback はソースがないため未確認。`endFrame` 約 3 ms の内訳は未確認。
- 残りの軽量化候補（MotionBlur オフ時の 17.2 ms 基準）: SoundRadar 約 7 ms（依頼済み）、フレーム終了処理 約 3 ms（Present と arke・playback を含む）、LightweightHud 約 1 ms、Strontium 自身の判定 約 0.3 ms。

## 2026-12-01 バニラ計測の準備（一時的にほかの Mod を外す）

- ゲーム本体の内訳を測る計時フックを追加: `MinecraftGame::updateGraphics`、`LevelRenderer::preRenderUpdate`、`LevelRenderer::renderLevel`、`LevelRendererCamera::renderSky`。`/stro stats` に「Game: …」の行。DLL SHA-256 `AF2BFA0CC9A631577FA8A558994E3201A2B35D1EDF365B7123D7F59112D9F085`、配置済み（一致、差し替え前の DECF7592… は `mod-backups\Strontium-20261201-005459`）。
- ユーザーの了承を得て、インスタンスの LeviLamina と Strontium 以外の 29 個を `mods_disabled` へ一時移動（一覧は `mods_disabled\strontium-test-moved.txt`）。4 GB のインスタンス複製は C ドライブ圧迫と LeviLauncher の認識が不明なため見送り。**計測後に必ず元へ戻す。** なお ModMenuBE はインスタンスに入っていた（mods に存在）。

## 2026-12-01 Mod なし（LeviLamina・LightweightHud・Strontium のみ）の計測

- 107 FPS、9.39 ms。ゲームロジック 0.60、グラフィック更新 6.86（描画全体 6.85 = UI 1.80〈本体 0.70、LightweightHud 1.10〉、レベル描画準備 1.49〈キュー作成 0.12〉、レベル描画 3.01〈ワールド描画 3.00、空 0.02〉、残り 約 0.55）、フレーム終了処理 1.09。
- Mod ありのフレーム終了処理は約 3 ms だったので、Present フック系 Mod（MotionBlur、ImpactPulse、arke、playback）で約 2 ms 増えている。
- 本体は約 7.8 ms（上限 約 128 FPS）。地形描画とチャンクの可視判定は RenderDragon の非公開処理で、安全に触れられる余地はほぼない。
- Strontium 自身の判定が 0.46 ms（24,181 回のブロック参照）で、全体の約 5%。これまでのベンチで差が出なかったのは、省いた分と判定コストが相殺していたためとみられる。
- 対応: フレーム内のセル判定をメモする直接マップ表（`CellCache`、32768 枠、フレームごと・リージョンが変わるごとにリセット）を追加。判定結果は変わらない（テスト 117 件成功）。`/stro stats` に実際のワールド参照回数を表示。DLL SHA-256 `04AFEC84E5828FB75111D55A7EC4FDAAEB0A45D56D5C56132E053E5BD24A4EA4`。2026-12-01 01:06 に配置（SHA-256 一致、差し替え前の AF2BFA0C… は `mod-backups\Strontium-20261201-010604`）。
- 結果（Mod なし、DLL 04AFEC84…）: 137 FPS、7.30 ms。判定コスト 0.46 → 0.188 ms（セル判定 15,455 回に対しワールド参照 118 回）。ワールド描画 2.37、描画準備 1.01、UI 1.51（本体 0.54、LightweightHud 0.96）、フレーム終了処理 0.90、ゲームロジック 0.42。72 体中 38.7 体を遮蔽で ShadowOnly に変更。
- ベンチ: OFF 142.3 → ON 142.5 FPS（+0.2%）、1% low 88.1 → 94.0（+6.7%）。平均 FPS はほぼ変わらず、1% low だけ改善。
- 結論: バニラの Bedrock クライアントには、Mod から外せる大きな CPU ボトルネックがない。データ駆動のエンティティ描画は軽く、ShadowOnly でも平均 FPS は伸びない。この環境で大きいのは自作 Mod 側（SoundRadar 約 7 ms、MotionBlur 約 5 ms、Present フック系 約 2 ms、LightweightHud 約 1 ms）。

## 2026-12-01 RenderDragon 内部の解析に着手（サンプリングプロファイラ）

- ユーザー依頼: 安全なフックに限定せず、逆アセンブル・GPU プロファイリングで地形描画・チャンクメッシュ生成・描画準備のボトルネックを特定し、根本的な改善の実現可能性を検証する。
- 外していた 28 個の Mod は元に戻した（mods 31 個、mods_disabled には作業前からある HotbarKeybinds のみ）。
- 道具: `bedrock_runtime_data` は暗号化または圧縮されていて読めないが、PreLoader.dll が逆引き `pl_lookup_symbol_disp(void*, size_t*, unsigned*)` / `pl_free_lookup_result` をエクスポートしている（preloader v1.16.2 の `pl/SymbolProvider.h`）。WPR は OS 標準で入っているが WPA/xperf は未導入。
- `/stro sample [3-30]`: CPU 上位 12 スレッドを約 1 ms ごとに一時停止してスタックを記録する（事前に読んだ各モジュールの `.pdata` と `RtlVirtualUnwind` で巻き戻し、停止中はメモリ確保・ロック取得なし、SEH で保護）。終了後に PreLoader で名前解決し、スレッドごとの exclusive/inclusive 上位と CPU 使用率、PDH の GPU 3D エンジン使用率を `mods/Strontium/profiles/profile-*.txt` に出力する。テスト 120 件成功、DLL SHA-256 `6924A963D773C42CD5E128F87E11B0D053DA41BBB5E3BB39226B8C1C954E29D8`、配置済み。
- 3 本のプロファイル結果（2026-12-01 01:27〜01:29、全 Mod あり）: メインスレッドの CPU 88〜100%、GPU 3D エンジン 12〜20%。チャンク読み込み中は Streaming Pool の各スレッドが 52〜68%、通常時は 12〜30%。メインスレッドの CPU 時間が上限を決めていて、GPU とチャンク生成スレッドには余裕がある。
- `pl_lookup_symbol_disp` は PreLoader のヘッダーで「DEPRECATED DONT USE」とされ、名前を返さなかった。代わりに `scripts/gen-symbol-names.sh` で SDK ヘッダーから clang の JSON AST を使ってマングル名 65,496 件を抽出し、`/stro symbols` でゲーム内の `pl_resolve_symbol_silent_n` に通して「RVA 名前」の対応表（`mods/Strontium/symbols/map.txt`）を作る方式に切り替えた。プロファイラは対応表があれば使う。取得済みのプロファイルは `scripts/annotate_profile.py` で後から名前付けできる。DLL SHA-256 `F00D2A52FA4223FFB991754CE40C6B1F4CA783552F36808DC486785E27C59E30` と names.txt を配置済み（差し替え前は `mod-backups\Strontium-20261201-014733`）。
- 逆アセンブル: メインスレッドの自己時間 1 位（exe RVA 0xbce09d0、7.9%）は、2 つのオブジェクトの型タグ（+2 のバイト）の組み合わせでジャンプテーブルに分岐し、16 ビットの ID を比べて真偽を返す小さな比較関数。呼び出し回数が非常に多いとみられる。呼び出し元を知るため、レポートに「自己時間上位の関数の呼び出し元経路（4 段）」と「ホットパス（各段で最も重い子）」を追加。DLL SHA-256 `82E3094B600EBC456D187AC02C8C1F5C08E0C847B56076C7ABDAD6D8829A0701`、配置済み（差し替え前は `mod-backups\Strontium-20261201-014903`）。
- `/stro symbols` 1 回目: 65,496 件中 0 件しか解決できなかった（`pl_resolve_symbol_silent_n` を直接呼んだ版）。抽出した名前は Mod が実際にリンクする `__imp_?$update@MinecraftGame@@QEAAXXZ` と一致している。LeviLamina と同じ `ll::memory::SymbolView::resolve` に切り替え、未知の名前と exe 外のアドレスを分けて数え、例をログに出す版（SHA-256 `C1E8D3BB5E3AAB4DEB21EB49307AB93AE70935C7944F1D80AC8F1E62C3ABC13F`）を配置した（差し替え前は `mod-backups\Strontium-20261201-021429`）。
- プロファイル（02:12、全 Mod あり）のホットパス: メインループ 96% → 描画 69%（playback・Strontium のフックを経由）→ LeviLamina の UI 描画イベント配信 33% → SoundRadar 18%（→ ゲームの UI 描画 → arke.dll のフック → … → 比較関数 0xbce09d0 が 8%）、LightweightHud 7.6%。自己時間 1 位の比較関数は本体の問題ではなく、SoundRadar の大量の fillRectangle が arke のフックを経由して UI 描画の奥で呼んでいたもの。
- 本体だけを評価するため、LeviLamina・Strontium・LightweightHud 以外の 28 個を再び `mods_disabled` へ一時移動した（一覧は `strontium-test-moved.txt`）。**計測後に戻す。**

## 2026-12-01 既存の RenderDragon 改造 Mod の調査と本体プロファイル

- LeviMC カタログと GitHub で調べた。Arke（LiteLDev、Java 版のシェーダーパックを D3D12 で動かす。README は「0 Performance Loss」と書くだけで数値はなくソースも非公開。インスタンスに入っていて、ホットパス上では UI 描画の奥と Present をフックしている）、BetterRenderDragon（シグネチャスキャンで bgfx の初期化とサンプラーフラグを書き換える。性能改善の数値はない）、RenderDragonShaderLoader（`readFile` と `BgfxFrameBuilder::endFrame` をフックし、毎フレーム mutex を 2 回取る）、NeuroDragon（Present フックで DLSS-NR/SR、コストは増える）、FPSUnlocker（`FrameBuilder::updateFramePacing(false)` と `updateFrameRateLimit(nullopt)` を呼び、Present で VSync を外す）、UtilityRenderDistanceExpansion（距離の拡張でコストが増える）。どれも地形描画やチャンクメッシュ生成そのものを高速化していない。
- `/stro symbols` 2 回目: 0 件。内訳は 57,126 件が未知の名前、8,370 件が exe 外（例: `0x277544A5860` の `?$OnBindingsReleased@View@OreUI@@QEAAXXZ`）。中継コードの可能性があるためジャンプ先をたどる処理と、先頭 16 バイトのログを追加した。
- 本体だけのプロファイル（02:17、Mod は LightweightHud と Strontium のみ）: メインスレッドの CPU 100%、GPU 13%。ホットパスはメインループ 96% → `MinecraftGame::updateGraphics` 71% → `GameRenderer::renderCurrentFrame` 71% → `LevelRenderer::renderLevel` 31% → `LevelRendererCamera::$render` 31% → 0x53e0df0 29% → 0x6eba910 28% → 0x1e874f0 14% → 0x6194b40 → 0x6179500 13% → 0x617xxxx 群 → 0x3f649f0 9%。UI 描画（0x4ccf520）18%、0x53f2c80 16%、`MinecraftGame::endFrame` 14%。Strontium のフック関数は Strontium.pdb（llvm-symbolizer）で特定した。
- RenderDragon の計測値を `/stro stats` に追加: `renderDragonFrameBuilder()`（MCAPI）から仮想関数で `getLastFrameTimings`（描画スレッド時間・完了待ち）、`getAverageGPUTime`、`getTargetFrameTime` を読む（FPSUnlocker が同じ vtable の後ろの関数を呼んで動いているので、並び順は信頼できると判断）。DLL SHA-256 `9AEBDD12D59AD1DABDC106DFDC0A890D5F3A6D1748CC147BE14EF4C339EF1B9F`、配置済み（差し替え前は `mod-backups\Strontium-20261201-022121`）。外している 28 個はまだ戻していない。

## 2026-12-01 本体のボトルネック特定（記号付き）

- `/stro symbols` 3 回目: 65,496 件中 7,999 件を解決（中継コードの追跡が効いた）。`scripts/annotate_profile.py` で本体プロファイルの 284 関数中 60 件に名前を付けた。`scripts/callees.py` で名前のない関数の呼び出し先を列挙。
- RenderDragon の計測値（Mod なし、131 FPS、7.61 ms）: 描画スレッド 2.22 ms（メインスレッドと並行）、メインスレッドが描画の完了を待つ時間 0.00 ms、目標フレーム時間 0（上限なし）、GPU 平均は 384（単位の取り違えとみられ、PDH の GPU 使用率 13% と合わせて GPU には余裕あり）。FPS はメインスレッドの CPU 処理だけで決まっていて、待ちや GPU・描画スレッドの詰まりはない。
- メインスレッドの内訳（%はメインスレッド時間に対する割合）: `GameRenderer::renderCurrentFrame` 71% のうち、`LevelRendererCamera::$render` 31%（ここで 0x53e0df0 = エンティティ描画ループ 29%、0x6eba910 = エンティティ 1 体の描画準備 28%。65 KB の内部関数で、`RenderParams::init`、Molang 変数、`getInterpolatedPosition`、`DataDrivenModel::setupAttachableNoChecks`/`renderAttachableNoChecks` を呼ぶ。その奥の 0x6179500 9.5 KB はアニメーション・Molang 評価とみられる）、UI 描画（`UIScene::$render`）18%、`RenderGraph::preRenderUpdate` 16%、`MinecraftGame::endFrame` 14%。
- 解釈: 地形描画は描画スレッド（2.2 ms）と GPU 側にあり、FPS を決めていない。チャンクのメッシュ生成は Streaming Pool で並列に処理され、FPS を決めていない。メインスレッドで最大の単独項目はエンティティ 1 体ごとの描画準備（約 20 µs/体）。ShadowOnly にしてもこの準備は走るため、これまでのカリングでは FPS が伸びなかったとみられる。
- 次の候補: 内部関数 0x6eba910（または呼び出し元 0x53e0df0 内の呼び出し）を、遮蔽中かつ影なしの対象だけ飛ばす。シグネチャスキャン＋版ガード＋起動時検証が必要。効果は Mob が多い場面で最大 1 ms 前後（約 15%）、Mob が少ない場面ではほぼゼロ。

## 2026-12-01 深夜: エンティティ描画の内部構造（逆アセンブル）

- 外していた 28 個の Mod は元に戻した（mods 31 個）。描画設定は `options.txt` で `graphics_mode:1`（ファンシー、Vibrant Visuals ではない）。このため ShadowOnly の要素は描画結果に寄与しないとみられる。
- 0x53e0df0（エンティティ描画ループ）: 描画キューのキー（Actor*、+0x1d8〜+0x1e0）と値（ShadowContext、+0x1f0〜）を並べて走査し、各 Actor について +0x320 の状態バイトを確認したうえで、`ActorRenderDispatcher::getRenderer` で描画器を調べる。データ駆動のものは 16 バイトの {Actor*, ShadowContext} をローカル配列に積む。旧来の描画器のものは `ActorRenderDispatcher::render` を個別に呼ぶ。最後に 0x6eba910 を **1 回だけ** `(rbp+0x30, rbp+0xd0)` で呼び、戻り値（処理数とみられる）を全体のカウンタに足す。
- 0x6eba910（65 KB、データ駆動 V2 の一括処理）: 第 1 引数の +0x18〜+0x20 にある 24 バイト要素の配列を処理する。ShadowContext を 3/2/1 で分岐する箇所（0x146ec6143、0x146ec64a1）は関数のおよそ 7 割の位置にあり、アニメーションや Molang の評価などの準備は分岐より前に全要素に対して行われるとみられる。ShadowOnly にしても FPS が伸びなかった理由と合う。
- 次の手（実装前の検証が必要）: 0x6eba910 の入口で、第 1 引数の配列から「遮蔽中かつ影なし」の要素を除いてから元の関数を呼ぶ（描画キュー自体は変えないので、前回の −27% の原因とみられる状態の作り直しを避けられる可能性がある）。前提として 24 バイト要素のレイアウト（どこが Actor* か）を確定する。フックはシグネチャ（先頭バイト列）一致＋ゲーム版の確認＋起動時検証、合わなければ無効化する。

## 2026-12-01 隠れたエンティティの描画準備スキップ（実験的、既定オフ）

- 逆アセンブル結果: エンティティループ 0x53e0df0 は、キューの各エントリについて 0x6eba680 を `add(batch, Actor*, renderer shared_ptr*, ShadowContext)` の形で呼ぶ。
  - true を返したエントリは、データ駆動バッチに入るので次のエントリへ進む。false なら旧来のディスパッチャで描画するリストへ回る。
  - add は 24 バイトの要素 {renderer データ, context, Actor*} を batch+0x18 のベクタに積む。燃焼中のアクターなどは batch+0x30 と batch+0x48 の別リストにも積む。
  - vtable 0x1e0（isEnchanted 相当）が true のアクターは false（旧来の経路）、0xf8（isInvisible）が true のアクターは ActorFlag 0x77 を見る。
- 実装: `src/mod/BatchSkipHook.cpp`。
  - RenderQueueHook が ShadowOnly に切り替えたアクターについて、add を呼ばずに true を返す。これで 0x6eba910 での準備処理（Molang、アニメーション）を丸ごと省く。
  - 条件: 設定 `entityCulling.skipHiddenPreparation`、ワールド描画中、ゲームスレッド、直近 600 フレームにゲーム自身の ShadowOnly / PlayerShadowMapOnly エントリが無いこと（影マップ不使用）。
  - 安全策: ゲームバージョン 1.26.60、および add の先頭 64 バイト、要素を積む箇所、呼び出し箇所、戻り値判定の 4 箇所のバイトが一致するときだけフックする。不一致なら `.stro stats` に理由を表示して何もしない。フックは設定をオンにした最初のフレームで設置する。
- GPT レビュー（gpt-6.2-sol）の指摘と対応:
  - original を LL が書き換える永続変数で受けるよう修正した。
  - disable 後の再設置を gClosed で防いだ。
  - unhook 失敗時に状態を保持するようにした。
  - 未対応 1: disable のドレインの競合は他のフックと共通の既存設計なので変更していない。
  - 未対応 2: 前フレームに自分で切り替えたアクターをゲームが自ら ShadowOnly にした場合は判別できない。影マップ使用時は他のアクターのエントリで 600 フレームの抑止がかかる想定（未検証）。
- 未検証: 実機での効果と表示。基準の場面はアクター 108 体、遮蔽で切り替えたもの 63 体/フレーム、8.36 ms（120 FPS、全 Mod 入り）。

### 実験版の配置

- 2026-12-01 14:03、Minecraft 終了後に「マイ1.26.60.05インスタンス」へコミット ecc7a17 の DLL と ModMenu を配置。旧 DLL と ModMenu はインスタンスの `mod-backups\Strontium-20261201-140352-539` に保存し、双方の SHA-256 を差し替え前と照合した。
- 配置後の DLL の SHA-256 は `87170B3569A311F0213CCD7917AC10B9395E24BC00C49DB08A57EC172F9AE8D9` でビルド成果物と一致。既存の config.json は差し替え前後で同一。xmake の Mod とテストのビルドは成功し、124 チェック、失敗 0。
- 新 DLL の起動ログとゲーム内挙動は次の起動で確認する。新機能単体の計測は同じ場所と視点で設定オフ／オンのそれぞれで `.stro bench` を実行し、Strontium 有効区間同士を比較する。

### 実機 1 回目: フック未設置（別 Mod が先にフック済み）

- `.stro stats`: `skip hook: disabled: batch add function bytes differ`。実行中プロセスのメモリを読むと、0x6eba680 の先頭 5 バイトが `E9 33 6C 4A BB`（jmp）に書き換わっていて、6 バイト目以降は元のコードのままだった。ジャンプ先はどのモジュールにも属さない確保メモリ（フック用の中継コード）で、`FF 25` による間接ジャンプが続いていた。ローカルにある Mod のソースと、インスタンス内の DLL の文字列には、この RVA もシグネチャも見つからず、どの Mod のフックかは特定できていない。
- このときのベンチ（同じ場所、全 Mod 入り）: 新機能オフで OFF 118.6 / ON 114.6 FPS（−3.4%）、新機能オンでも OFF 116.9 / ON 112.9 FPS（−3.4%）。フックが入っていなかったので、差が出ないのは当然。Strontium 自体のコスト 0.2〜0.3 ms がそのまま損になっている。
- 対応: 先頭が `E9` で、6 バイト目以降が元のコードと一致する場合はフック済みとみなし、LeviLamina のフックとして連結する。状態表示は `active, chained after another mod's hook`。

### 実機 2 回目: フック有効（連結）

- `.stro stats`: `skip hook: active, chained after another mod's hook`。準備を省いた数は 42.2 体/フレーム（遮蔽で切り替えたもの 40.2、距離 2.0）。ゲーム自身の ShadowOnly エントリは 0。world view は 1.87 ms（前回の別の場面では 2.14 ms）。
- `.stro bench`（全 Mod 入り）: OFF 113.1 FPS（1% low 64.5、8.84 ms）/ ON 118.7 FPS（1% low 59.6、8.43 ms）、+4.9%。新機能なしの同じ場所では −3.4% だったので、新機能の効果はおよそ +8 ポイント（約 0.7 ms）。
- 1 回だけの計測。1% low は悪化（64.5 → 59.6）しているが、ばらつきか、遮蔽が外れた直後に準備が再開するときのスパイクかは未確認。

### 実機 3〜4 回目と計測方法の変更

- 追加のベンチ（同じ場所、新機能オン）: −5.5%（OFF 124.5 / ON 117.6）と +4.8%（OFF 127.2 / ON 133.3）。3 回の平均は +1.4% だが、同じ条件で ±5% ぶれていて、OFF 側だけでも 113〜127 FPS の幅がある。10 秒ずつ順番に測る方式では、この差を判定できない。
- 見た目: 壁の裏にいた Mob が出てくるときの崩れはなかった（ユーザー確認）。
- 対応: `/stro bench N` を、約 5 秒ずつの交互計測（OFF→ON、ON→OFF を繰り返す、ウォームアップ 1 秒）に変更し、ラウンドごとの差も表示するようにした。テストでは、一定の速さで重くなっていく場面でも差が 1% 未満に収まることを確認した（132 チェック、失敗 0）。

### 実機 5 回目: 交互計測（`.stro bench 30`、6 ラウンド）

- 新機能オン、壁越しで Mob が多い場所。OFF 119.3 FPS（1% low 64.2、8.38 ms）/ ON 133.8 FPS（1% low 73.0、7.47 ms）、全体で +12.1%。
- ラウンドごとの差: +13.5 / +6.5 / +51.5 / +6.5 / +6.3 / +2.8。6 ラウンドすべてプラス。+51.5 は外れ値（OFF 側の区間で引っかかりがあったとみられる）なので、全体の +12.1% は過大。中央値は +6.5%（約 0.5 ms）で、これを実際の効果の目安とする。1% low も改善（64.2 → 73.0）。
- 結論: Strontium は、この場面で初めて一貫して FPS を上げた。効いているのは、隠れた Mob の描画準備を省く処理（0x6eba680 のフック）。

### 遮蔽判定のコスト削減（2026-12-01 夕方）

- 判定を回す条件を絞った（`f3efddd`）: バッチスキップのフックが動いていないとき、またはゲームが影マップを使っていないときは、キューの遮蔽判定を止める。ShadowOnly への切り替えだけでは何も省けず、判定のコストがそのまま損になるため（−3.4% の原因）。ゲーム自身の ShadowOnly エントリの監視は続ける。
- レイ判定の高速化（Antigravity / gemini-4-neon が実装）: `Occlusion.hpp` の floor・ceil を整数変換に置き換え、CellCache のスロットを 16 バイトに詰め、castRay にタイのない場合の単一比較の高速経路を追加し、testBox の点生成と中心に最も近い点の選択を 1 回の走査にまとめた。旧実装をテストに `reference` として残し、25 万本のレイと 2.5 万個の箱で、結果・予算・isOccluder の呼び出し順の一致を確認した。マイクロベンチ（キャッシュあり）では clang-cl で 1.17〜1.20 倍、MSVC で 1.40〜1.55 倍。
- GPT レビュー（gpt-6.2-sol）の指摘:
  - 高: 巨大な箱で面ごとの点数の計算が int でオーバーフローし、`points[128]` の範囲外に書き込む → `ceilSteps` を 2^20 で頭打ちにし、回帰テストを追加して修正。
  - 中: 予算をローカル変数で持つため、コールバック中に見える予算が変わる → Strontium のコールバックは予算を読まないので、コメントの明記だけ。
  - 中: FMA が有効なビルドでは中心に最も近い点の選択が変わりうる → 本 Mod は /arch:AVX2 を使っておらず、結果（Hidden/Visible）にも影響しないので記録のみ。
  - 低: コールバックが引数を書き換える呼び出し方 → 該当なし。
- テスト 144 チェック、失敗 0（clang-cl と MSVC の両方）。
- 実機（`f6e5476`、`.stro bench 30`、6 ラウンド交互）:
  - 壁の向こうに Mob が多い場所: OFF 142.9 / ON 160.2 FPS（1% low 92.9 → 98.6）、+12.1%、ラウンドごとに +9.9 / +14.6 / +10.6 / +12.0 / +14.2 / +11.5。全ラウンドがプラスで外れ値もない。前回の中央値 +6.5% から改善。
  - 開けた場所: OFF 121.9 / ON 121.7 FPS（1% low 82.7 → 83.3）、−0.2%、ラウンドごとに −1.9 / −3.7 / +3.4 / +1.1 / +0.6 / −0.4。誤差の範囲で、損は見られない。

### 先にフックしていた Mod の特定と既定値の変更

- 0x6eba680 を先にフックしていたのは Arke（`mods/arke/arke.dll`）。DLL のファイルオフセット 0x825 付近で `lea rcx, [rax+0x6eba680]` として RVA をそのまま埋め込み、0x5e27530・0x533c5a0 などと並べてグローバル変数に保存している。Arke の `config.json` が `enabled: false` でも、フックそのものは入る。
- Arke でシェーダーパックが有効なときは、Arke が独自に影を描いていて、隠れたアクターも必要とする可能性がある。そこで `ArkeGuard.cpp` を追加した。設定の監視スレッドが 500 ms ごとに arke.dll が読み込まれているかと、Arke の `config.json` の `enabled` を確認する。有効、または読めないときは、準備処理の省略とキューの遮蔽判定を止める。`.stro stats` には `(paused: Arke shaders on)` と表示する。
- ユーザーの判断で `skipHiddenPreparation` を既定でオンにした（見た目への影響がないため）。旧 config にキーがない場合もオンになる。テストは 144 チェック、失敗 0。

### Vibrant Visuals（1 回目の stats）

- VV オン、壁の向こうに Mob が多い場所: 80 FPS、フレーム 12.47 ms（world view 3.10、level pre-render 2.92、UI 2.57、end frame 1.57）。RenderDragon の描画スレッドは 9.57 ms（バニラ設定では 2.2 ms）。メインスレッドの待ちは 0.01 ms で、VV でもメインスレッドが FPS を決めている。
- ゲーム自身の ShadowOnly エントリは 0/フレーム。VV でもキューはすべて FullDraw で、影マップは同じエントリから描かれるとみられる。このため「ゲームの ShadowOnly エントリで影マップを検出する」仕組みは VV を検出できず、準備処理の省略が動いていた（40.4 体/フレーム）。隠れた Mob の影が消えていた可能性がある（未確認）。
- 対応: `IOptionRegistry::isVibrantVisualsEnabledAndSupported()` を 30 フレームごとに読み、VV のときは準備処理の省略を止める。キューの ShadowOnly への切り替えは続ける（影を残して本体の描画だけを省く想定。VV で影が残るかは未確認）。

### VV のプロファイル（profile-20261201-181849、10 秒、全 Mod 入り）

- スレッド: メイン 100%。Rendering Pool(0) 56% と (1) 48%、Streaming Pool 0〜6 は各 45% 前後、MC_SERVER 15%。GPU 3D は 74%。VV でもメインスレッドが詰まっていて、GPU には余裕がある。
- メインスレッドの内訳（inclusive）:
  - `GameRenderer::renderCurrentFrame` 70%
  - `mce::RenderGraph::preRenderUpdate` 23.5% → `LevelRenderer::preRenderUpdate` 22.4% → 0x53344e0（24 KB、`RenderChunkInstanced::promoteSortedGeometry` を呼ぶ地形チャンクの処理。arke.dll+0x71080 がフックしているが、Arke 自身の時間はほぼない）19.2%、うち自己時間 8.2%。その中の 0x537dde0 → 0x537dad0 9.9% は、チャンクの地形レイヤーごとに `RenderChunkSorter::getRangeIndices` と `TerrainMaterialVariationManager::getMaterial` を呼ぶ。
  - `LevelRendererCamera::$render` 23.6% → エンティティ 0x53e0df0 17.7%（0x6eba910 17.1%）
  - `UIScene::$render` 18%
  - `MinecraftGame::endFrame` 14.9%（arke.dll+0x5d720 → 0x66226b0 14.2%）
- 解釈: VV で増えたのは、地形チャンクごと・レイヤーごとの描画リスト作り（メインスレッド約 2.4 ms）。VV は影のカスケードなどで、地形リストを視点ごとに何度も作っているとみられる（未確認）。エンティティの準備は、このときまだ省略が有効だった（VV 検出前の版）。
- VV、省略を止めた版（`5319754`）での目視: 隠れた Mob の影は `.stro off` と `.stro on` で変わらなかった（ユーザー確認）。`.stro stats` は `paused: Vibrant Visuals shadows`、判定コストは 0.151 ms。
- VV の `.stro bench 30`: OFF 73.3 / ON 71.2 FPS、−2.8%、ラウンドごとに −1.4 / +3.7 / +1.5 / −1.8 / −18.2 / −0.0。−18.2 を外れ値として除くと、ほぼ 0（中央値は −0.7 前後）。VV では今のところ効果がなく、判定のコストだけがかかっている。
- GPU が詰まる PC（低スペック GPU で VV）なら、ShadowOnly への切り替えで本体の描画を省ける分が効く可能性があるが、未確認。

### VV: 空の光が届かない隠れた Mob の省略（案A、実験的、既定オフ）

- 遮蔽または距離で ShadowOnly にした Mob のうち、当たり判定（AABB）が重なるセルのどれにも空の光が届いていない（`BlockSource::getBrightnessPair().sky == 0`）ものを `gQueueSkyDark` に記録する。VV のときは、この Mob に限ってバッチへの追加を省く。セルが 48 個を超える大きな Mob は対象外。
- 根拠: 空の光が 0 の場所には太陽・月の光が直接届かないので、影マップに影を落とさない。光源（松明など）による Mob の影が VV にあるかは未確認。そのため設定 `entityCulling.skipUnlitInVibrantVisuals` は既定オフにし、ModMenu に「実験的」と表示する。
- `.stro stats` の `Preparation skipped/frame: x (no sky light y)` で数を見られる。テストは 145 チェック、失敗 0（clang-cl）。
- 案B（0x53344e0 の地形処理の解析）は、DeepSeek（1z/deepseek-v4.1-flash）が並行して調査中。報告は `research/terrain-0x53344e0.md` に出る。

### 案B: 地形チャンクの描画リスト（0x53344e0）の解析（Gemini 4 Neon、`research/terrain-0x53344e0.md`）

- 0x53344e0 は `LevelBuilder::_prepareRenderChunkRenderList`。exe 内の RTTI 文字列 `_prepareRenderChunkRenderList@LevelBuilder@` は自分でも確認した。`LevelRenderer::preRenderUpdate` から毎フレーム 1 回呼ばれる。
- VV で重くなる理由（Gemini の解析で、未検証）: VV では影用カメラ（`mLevelRendererShadowCamera` +0x490、雲の影用 +0x4a0）が加わり、カメラが 1 台から 2〜3 台になる。その結果、カメラごとの可視チャンクを FNV-1a ハッシュで重複を除いて和集合にする処理が毎フレーム走り、対象チャンク数も 2〜3 倍になる。最後に全チャンクを `mCameras[0]` の `LevelRendererCamera::queueChunk`（0x537dde0）へ、近いチャンクは 17 レイヤー、遠いチャンクは 10 レイヤー分すべて渡している。
- プロファイル上の割合（VV、メインスレッド）: queueChunk 9.9%（約 1.2 ms）、`_addToRenderChunkQueue`（0x537dad0）6.5%、0x53344e0 の自己時間 8.2%。`getMaterial` は上位に出ておらず、Gemini の「0.2〜0.5 ms 削減」という見積もりは過大とみられる。
- 単純にスキップすることはできない: `LevelRendererPlayer::createViewRenderObject` が `mChunkRenderObjects` を move しているので、0x53344e0 を省くと次のフレームの地形が空になる（Gemini の指摘）。
- 候補（どれも未着手）: ① queueChunk で空のレイヤーを呼ばない、② 0x53344e0 の重複除去を配列化する、③ カメラ静止時に結果を使い回す（寿命管理が難しい）。
- 変更: VV では松明などの点光源も Mob の影を落とす（Microsoft の Deferred Lighting の資料と、Point Light Shadow Quality 設定の説明による）。そのため対象を「空の光もブロックの光も 0 の、真っ暗な場所」に絞った（`getBrightnessPair` の sky == 0 かつ block == 0）。敵対 Mob はブロックの光が 0 の場所に湧くので、明かりのない洞窟の Mob がおもな対象になる。点光源の影の届く距離が、ブロックの光の届く範囲（約 14 ブロック）を超えないかは未確認。

### 2026-12-01 VV darkness skip, in-game result (build f895df0)
- Unlit cave, VV on, skipUnlitInVibrantVisuals on: stats "Preparation skipped/frame 34.0 (in darkness 34.0)" of 35 occlusion-switched; cost 0.111 ms/frame.
- `/stro bench 30`: OFF 100.2 FPS (1% low 59.4) | ON 110.6 FPS (1% low 62.2) | +10.4% | rounds +4.8 +20.3 +21.4 +4.7 +8.5 +4.7 (all positive).
- Pending: torch-near shadow check (off/on visual compare). Stats line "GPU avg 5044.39 ms" in VV is a broken readout, to investigate.
- Torch placed near the hidden mobs: "in darkness" dropped 34 -> 14.7 of 34 switched (lit mobs are no longer skipped, as intended). Visual off/on compare not yet reported.
- GPU avg fix: getAverageGPUTime() returns milliseconds (read 5.04/5.72 next to a 5.8-6.0 ms render thread); the x1000 was removed. DLL CFC4C03A..., not deployed yet (game running).
- 2026-12-01: user saw no visual difference off/on with the torch -> skipUnlitInVibrantVisuals now defaults to true ("experimental" dropped from the label). Tests 146/0. DLL 92D5B8E9..., modmenu D0F93034..., deployed with the GPU-unit fix; backup mod-backups\Strontium-20261201-223355. User config already had the key true (unchanged).
- 2026-12-01: `/stro diagnose [3-30]` (one-shot): stats at 2 s (also logged as "Stats:"), UI listener timing 2-7 s, sampling from 3 s. Timing hooks tag the game thread's frame section (PhaseScope); the sampler records it per sample and the report adds "Game thread by frame section" with owner module (first non-Windows module from the leaf), leaf module, mods on the stack, top functions. Stats now split end frame into game vs other mods (Lowest-priority inner hook). GPT-5.5 review: no high/medium; fixed Windows-dir prefix check, already-running UI profile message, no split when the inner hook is missing. Tests 150/0. DLL 0BB0D8ED..., deployed.

### 2026-12-02 6 か所 `.stro diagnose` と `terrain.fastChunkQueue`（実験的、既定オフ）

- 6 か所の `.stro diagnose`（DLL `0BB0D8ED…`、起動〜終了までエラーなし）:
  - VV オン洞窟（壁なし）: 124 FPS / 8.03 ms（pre-render 0.63、render level 2.03、UI 2.64、end frame 0.99、描画スレッド 6.23、GPU 73%）
  - VV オン洞窟（壁あり）: 131 FPS / 7.66 ms（ShadowOnly 34.0、暗所 0 でスキップ 0）
  - VV オン地上: 45 FPS / 22.09 ms（**pre-render 7.99 ms〈36%〉**、end frame 5.23 ms〈game 5.23、other mods 0.00、描画スレッド 20.00 ms 待ち 2.98 ms〉、UI 3.36 ms〈LightweightHud 2.70 ms〉、GPU 74%）
  - VV オフ地上: 172 FPS / 5.80 ms（**pre-render 1.59 ms〈27%〉**、UI 1.90、end frame 0.73、描画スレッド 2.50、GPU 27%）
  - VV オフ洞窟（壁なし）: 165 FPS / 6.05 ms（render level 1.29、UI 2.34〈LightweightHud 0.93、Neat 0.55、SoundRadar 0.24〉）
  - VV オフ洞窟（壁あり）: 254 FPS / 3.94 ms（37 体中 36 体スキップ、render level 0.21 ms、判定コスト 0.078 ms）
- `end frame` の他 Mod 上乗せは全 6 か所で 0.00 ms（`arke.dll` は 0〜1%）。VV オン地上の `level pre-render`（7.99 ms）は `0x53344e0` 自己時間 40.8%、`getRangeIndices` (`0x6b0d1d0`) 19.9%、`queueChunk` (`0x537dde0`) 11.2%、`_addToRenderChunkQueue` (`0x537dad0`) 6.9%、`0x56b9770` 6.1%、`getMaterial` 1.6%。
- 実装: `src/core/TerrainQueue.hpp` + `src/mod/TerrainQueueHook.cpp`（設定 `terrain.fastChunkQueue`、既定 `false`）。
  - `LevelRendererCamera::queueChunk` (`0x537dde0`) をフックし、10〜17 レイヤーの `_addToRenderChunkQueue` / `getRangeIndices` / `createLayerRenderObject` をインライン展開して空レイヤー呼び出しを撤廃、`getMaterial` (`0x5ac9680`) をフレーム単位の 2 スロット thread-local LUT でキャッシュ。ベクタ再確保のみゲーム本体の `0x38392c0` を呼ぶ。1.26.60 バージョンガード＋8 箇所バイト検証＋17 レイヤー定数検証付き。
- GPT-6.2-sol 初見レビュー反映:
  - High: マテリアルキャッシュをフレーム単位（`frame` をキーに追加）にして解放済みノード参照・ABA 問題を排除。アンフック競合は既存フック群と共通の設計のため維持。
  - Medium: `addToChunkQueue` 戻り値と `ChunkLayerRenderObject` 先頭を `uint64_t chunkIdx` に修正、`readable()` 失敗時の未マップ参照を修正、他 Mod の先頭 `E9` フックがある場合はチェーンせず安全に無効化するよう変更。
  - Low: 頂点バッファ tag 3 の第 2 ストリーム読み取りを短絡評価に修正。
- 検証: `strontium_tests` 180 チェック、失敗 0。`Strontium.dll` ビルド成功（警告なし）。
- 配置: `マイ1.26.60.05インスタンス` へ配置（バックアップ `mod-backups\Strontium-20261202-014818`）。SHA-256 一致: `Strontium.dll` `01729D9CABB69FA34CD388280FED944F9E92052E30E19C12CE03DF02FD6FA347`、`modmenu.json` `1878C59B4C574AE8650D2E88426E129FCEF6A8429DAB827E71FF34B072906BAB`。既存 `config.json` は未変更。実機での描画・ベンチは未確認。

### 2026-12-02 `fastChunkQueue` 実機検証結果と `terrain.limitShadowChunks` への置き換え

- `fastChunkQueue` 実機検証（VV オン地上）:
  - 6,773 チャンク（非空レイヤー 8,505、1 チャンク平均 1.25 レイヤー）で正常動作。
  - `.stro bench 30`: OFF 87.8 FPS (11.39 ms) / ON 87.5 FPS (11.42 ms)、−0.3%（誤差の範囲）。
  - 同地点 `.stro off` vs `.stro on`（3,075 チャンク）: `level pre-render` 2.81 ms → 2.73 ms（−0.08 ms のみ）。命令数ではなくヒープ上に散らばったチャンク配列のキャッシュミス自体が律速と判明したため、複雑な `fastChunkQueue` は撤去。
  - 日本語チャット入力時に `amdxc64.dll`（`ID3D12Device::CreateGraphicsPipelineState` 経由、`0xC000001D`）でクラッシュが 1 回発生（Strontium のスタックフレーム無し）。
- 代替実装: `terrain.limitShadowChunks`（既定 `false`）＋ `terrain.shadowChunkDistance`（既定 `64`、16〜512 ブロック）。
  - `LevelRendererCamera::queueChunk`（`0x537dde0`）の入口で `mVisibleCameraSet`（`shared+0x3f`）と `mDistanceFromCamera2`（`rci+0x0`）を確認し、確認済みの影専用ビット（`0x02`/`0x04` のみ、プレイヤーカメラ bit 0 なし）かつ設定距離超のチャンクを早期 `return` で省略。プレイヤー視界内の全チャンクと近距離の背後・上空の影チャンクはそのまま残す。
  - メインスレッドのキュー投入と RenderDragon 描画スレッド（VV 地上で 18.5〜20 ms）の双方の負荷を直接減らす狙い。
- GPT-6.2-sol 初見レビュー反映: High なし。Medium（`E9` 連結許可を廃止し先頭完全一致のみ許可）と Low（確認済み影ビット `0x02`/`0x04` 以外の未知ビットは通す）を反映。
- 検証: `strontium_tests` 169 チェック、失敗 0。`Strontium.dll` リリースビルド成功（警告なし）。
- 配置: `マイ1.26.60.05インスタンス` へ配置（バックアップ `mod-backups\Strontium-20261202-1018` 系）。SHA-256 一致確認済み。既存 `config.json` は未変更。実機効果・見た目は未確認。

### 2026-12-02 VV 影距離制限（視界内チャンクの影ビット解除）＋ `.stro stats` 自動ログ出力（コミット `1259eef`）

- 実装: `classifyShadowChunk`（`Keep` / `StripShadowBits` / `Skip`）で、距離超過の視界内チャンクから `mVisibleCameraSet`（`shared+0x3f`）の影ビット `0x06` をゲームスレッド上で一時解除・RAII 復元。`.stro stats` は毎回 `latest.log` へ自動記録。
- GPT-6 Luna 初見レビュー: High なし。Low 2 件（負距離ガード・未使用 `mLogStats` 削除）を反映。
- テスト: 173 チェック、失敗 0。ビルド成功（警告なし）。
- 配置: `マイ1.26.60.05インスタンス` へ配置完了（バックアップ `mod-backups\Strontium-20261202-113411`）。SHA-256 一致: `Strontium.dll` `7D54C3056E1040FFF774686DA871A5F705EDDC3F136C6ABC31BBE2263FC6BCEC`、`modmenu.json` `9272CC67329A24BA83325BC44A907D2E93230C22990007DB16224EE2EBF6B992`。既存 `config.json` は保持（前回オンにした `limitShadowChunks: true` そのまま）。実機効果・影の見た目は未確認。

### 2026-12-02 VV 影距離制限の実機検証結果と撤去

- 実機結果（VV オン地上、コミット `1259eef`）:
  - 3,022.8 チャンク中、影ビット解除 166.4、影専用スキップ 29.6（合計約 6.5%）。バニラ VV はもともと遠方チャンクの大半に影ビットを付けていない。
  - `.stro bench 30`: OFF 94.5 FPS (10.58 ms) / ON 94.7 FPS (10.56 ms)、+0.2%（誤差の範囲）。64 ブロックに影の境界が見える割に FPS 効果が出なかった。
- 対応: `terrain.limitShadowChunks`（`TerrainQueue.hpp` / `TerrainQueueHook.cpp`）を撤去。`.stro stats` の常時自動ログ出力は維持。
- 検証: `strontium_tests` 150 チェック、失敗 0。`Strontium.dll` ビルド成功（警告なし）。ゲーム起動中のため未配置。

### 2026-12-02 背後エンティティ即座カリング・VV 明所レイキャスト排除・Sodium Extra 系オプション

- 調査: `LevelRendererCamera::$queueRenderEntities` (`0x537fe50`) はエンティティの視錐台カリングを行っていない。`mce::Camera::updateViewMatrixDependencies` (`0x5a54d20`) の逆アセンブルで `mWorldSpaceCamera.mForward` が正規化済みカメラ前方ベクトルであることを一次確認。
- 実装（すべて SDK 正式メンバー・MCAPI のみ、未公開 RVA 追加なし）:
  1. `entityCulling.cullBehindCamera`（既定 `true`、画質完全維持）: `isBoxBehindCamera()` でカメラ平面より後ろ（マージン 0.5 + `actorMargin`）のエンティティをレイキャスト前に即スキップ。
  2. VV オン時の明所レイキャスト排除: `RenderQueueHook` で暗所判定（`skyDark`）を遮蔽レイキャスト直前に遅延評価し、スキップ対象外の明るい Mob への無駄なレイテスト（約 0.14 ms）を排除。
  3. 任意視覚オプション（既定 `false`）: `particleCulling.disableAll`、`visuals.disableRainEffects`（`doRainUpdate`）、`visuals.disableSky`（`renderSky`）。
- GPT-6 Luna 初見レビュー反映: High なし。Medium（`skyDark` の遅延評価化）と Low（`isBoxBehindCamera` の有限性チェック追加）を反映。
- 検証: `strontium_tests` 163 チェック、失敗 0。`Strontium.dll` リリースビルド成功（警告なし）。
- 配置: `マイ1.26.60.05インスタンス` へ配置完了（バックアップ `mod-backups\Strontium-20261202-120840`）。SHA-256 一致: `Strontium.dll` `D5874C00E788369AF4F048F08BE060DD4A184E13259E7513D4D4FBDAC66374A8`、`modmenu.json` `845EBC9D4A7DFD4E574DF804179C83ED1F7D2CDDF00F2D62F3E8A485AB0DE728`。実機確認は未実施。

### 2026-12-02 エンティティ描画数上限（近い順）＆地形サブチャンク垂直・距離カット

- 実装（すべて既定オフ `0`、旧 `config.json` 互換維持）:
  1. `entityCulling.maxVisibleEntities`（0〜512、既定 `0`）: `RenderQueueHook` で通常カリングを通過した保護対象外エンティティ（`ActorCategory::Never`・ローカルプレイヤー・騎乗物・`!occludePlayers` 時のプレイヤーは保護）を `partitionClosestCap()`（O(N) `nth_element`）で近い順に N 体だけ残し、残りを `ShadowOnly`（VV 暗所時はスキップ対象）へ切り替える。
  2. `terrain.maxVerticalDelta`（0 または 32〜256、既定 `0`）＆ `terrain.maxDistance`（0 または 48〜512、既定 `0`）: `src/core/TerrainCull.hpp` + `src/mod/TerrainQueueHook.cpp`。初回有効化時にのみ `LevelRendererCamera::queueChunk`（RVA `0x537dde0`、1.26.60 バージョンガード＋PE ヘッダ検証＋4 箇所 66 バイト検証付き）をフックし、サブチャンク中心 Y とカメラ Y の差、または距離二乗が上限を超えたサブチャンクを早期 `return` でスキップ。両方 `0` へ戻した際は実行中スレッド競合を避けるため即パススルーで維持し、Mod 無効化時に `inFlight` ドレイン後に解除する。
- GPT-6 Luna 初見レビュー反映:
  - High なし。
  - Medium: `RenderHooks.cpp` の `eye` / `distSq` の有限性チェック追加、`modmenu.json` の `maxVisibleEntities` 説明に保護対象除外を明記。`TerrainQueueHook.cpp` の `readable()` / `matches()` の加算オーバーフロー防止と DOS/NT ヘッダ検証を追加（`ll::data::Version` は `major/minor/patch` の 3 要素のため、ビルド特定は 66 バイトの RIP 相対オフセット込み命令一致で担保。`detour` 内の `shared` は既に null チェック済み）。
  - Low: 両設定 `0` 時のパススルー維持は実行中競合回避の意図的設計としてそのまま。
- 検証: `strontium_tests` 178 チェック、失敗 0（`partitionClosestCap`, `decideTerrainSubChunk`, 旧 `config.json` 互換テスト含む）。`Strontium.dll` リリースビルド成功（警告なし）。
- 配置: ゲーム停止確認後、`マイ1.26.60.05インスタンス` へ配置完了（バックアップ `mod-backups\Strontium-20261202-124945`）。SHA-256 一致: `Strontium.dll` `25564B5340491C1AE6F650C712FDFAD5EFE0748C3AC338C4548CB3DBFFBA520E`、`modmenu.json` `B58D07E892D1C9570AE69DA8B66CB9A167D2F5A722A777C876BEA3C3BFC87AAD`。既存 `config.json` は保持。実機確認は未実施。

### 2026-12-02 地形制限の実機計測結果と 5 平面視錐台（Frustum）カリング

- 実機結果（`1869f8d`、`maxVisibleEntities: 48`、`terrain.maxVerticalDelta: 48`、`terrain.maxDistance: 96`）:
  - `.stro stats`: 200 FPS（5.00 ms）。地形キュー 1,292.5 チャンク中 1,177.5 スキップ（垂直 747.2 + 距離 430.3、約 91%）。エンティティ 58.0 中 26.9 スキップ（遮蔽 25.9 + 背後 1.0）。
  - `.stro bench 30`: OFF 141.8 FPS (1% low 20.3, 7.05 ms) / ON 192.8 FPS (1% low 104.9, 5.19 ms)、**+36.0%**。ラウンド別 `+110.9 / +20.5 / +28.2 / +35.7 / +22.6 / +27.5`（外れ値除き中央値約 +27.8%）。
- 実装（SDK 正式メンバー `mce::Camera` のみ、画質劣化ゼロ・既定オン `entityCulling.cullBehindCamera` を拡張）:
  - `src/core/Culling.hpp`: `CameraFrustum::build()`（背後＋左右上下の 5 平面、FOV に +0.14 rad ≒ +8° の安全マージン＋基底直交性・範囲検証、条件外は背後 1 平面へフォールバック）と `isBoxOutsideFrustum()` を追加。
  - `src/mod/RenderHooks.cpp`: `RenderQueueHook` および `WorldPassHook` で `mWorldSpaceCamera` から視錐台を構築（`mPosition` と `eye` の整合ガード付き）。エンティティ（`decideActor`）に加え、ブロックエンティティ（`shouldSkipBlockActor`）にも同一フレーム・同一 `eye` 照合付きで画面外即スキップを適用。
- GPT-6 Luna 初見レビュー反映:
  - High なし。
  - Medium: `BlockActorDrawHook` で古い視錐台を使わないよう、`WorldPassHook` でも `gFrustum` / `gFrustumEye` / `gFrustumFrame` を更新し、同一フレームかつ `eye` 差 1 ブロック以内で照合するよう修正。
  - Low: `CameraFrustum::build()` の基底直交性許容誤差を `0.1` → `0.02` へ厳格化。
- 検証: `strontium_tests` 196 チェック、失敗 0。`Strontium.dll` リリースビルド成功（警告なし、SHA-256 `214692B07A5F95EC723CA56218F9BA43142333138DB202D3632C2D7B9D63C9EC`）。
- 配置: `Minecraft.Windows.exe` 停止確認後、`マイ1.26.60.05インスタンス` へ配置完了（バックアップ `mod-backups\Strontium-20261202-151447`）。SHA-256 一致: `Strontium.dll` `214692B07A5F95EC723CA56218F9BA43142333138DB202D3632C2D7B9D63C9EC`、`modmenu.json` `B4970E6FC5F029CFADD482CB678A6425FC721ADE8E407910C62683E0A73FAED7`。既存 `config.json` は保持。実機確認は未実施。
- 補足: `ModMenuBE.dll`（v0.2.1）は内部に `en_US` / `zh_TW` のみ保持しており `ja_JP` 非対応のため、`Strontium/modmenu.json` に `ja_JP` があっても ModMenuBE 側では `en_US` にフォールバックすることを確認。

### 2026-12-02 パーティクル視錐台カリング・ネームタグ抽出スキップ・エンティティエフェクト省略

- 実機確認（`eaa4c2c`、`maxVisibleEntities: 0` に戻した後）: 正面 57 体で誤カリング 0 体・判定コスト 0.023 ms/frame・ベンチ −0.5%（誤差）。上向き（画面外）で FPS 倍増（ユーザー体感）。
- 実装（すべて SDK 正式メンバー・`MCAPI` のみ、未公開 RVA 追加なし）:
  1. `buildCameraFrustum()` の位置整合チェックを `camera.mCameraPos` 基準へ修正し、カメラ相対座標 `(0,0,0)` でも 5 平面視錐台が確実に有効になるよう改善（`.stro stats` に `5p`/`1p` を表示）。
  2. `ParticleExtractHook`: `SharedCamera` 経由で `CameraFrustum` をスナップショット共有し、画面外のパーティクルエミッター AABB（マージン 1.5 ブロック）を `$extractForRendering` 前にスキップ（画質劣化ゼロ）。
  3. `NameTagExtractHook`（`ActorRenderDispatcher::extractRenderTextObjects`）: カリング済みアクター（ゲームスレッド上）のネームタグ抽出を自動スキップ。任意設定 `visuals.disableNameTags`（既定 `false`）で全ネームタグ抽出をスキップ。
  4. `EntityEffectsHook`（`LevelRendererPlayer::$renderEntityEffects`）: 任意設定 `visuals.disableEntityEffects`（既定 `false`）で追加エフェクトパスをスキップ。
- GPT-6 Luna 初見レビュー反映: High なし。Medium（`WorldPassHook` の非ゲームスレッド呼び出しで共有視錐台を空で上書きしないよう `onGameThread()` でのみ `publish`）および Low（`modmenu.json` の `disableEntityEffects` に説明文追加）を反映。
- 検証: `strontium_tests` 198 チェック、失敗 0。`Strontium.dll` リリースビルド成功（警告なし）。
- 配置: `Minecraft.Windows.exe` 停止確認後、`マイ1.26.60.05インスタンス` へ配置完了（バックアップ `mod-backups\Strontium-20261202-182341`）。SHA-256 一致: `Strontium.dll` `69D4D85BFCDF0C82BD5B220171B53A327296FEF462F7EC99D6E63E6FC45FE3EE`、`modmenu.json` `16D1576D8731FA7DBC771A4C78EAC07625D361EDA9A5AB54B0F3E2EDD23CC899`。既存 `config.json` は保持。実機確認は未実施。

### 2026-12-02 平地向け地形最適化（地下専用カット・遠方草花レイヤーカット）

- 実装（すべて既定オフ `0`、旧 `config.json` 互換維持）:
  1. `terrain.maxBelowDepth`（0 または 16〜256、既定 `0`）: [TerrainCull.hpp](src/core/TerrainCull.hpp) の `decideTerrainSubChunk()` でサブチャンク上端（`chunkPosY + 16.0`）が `eyeY - maxBelowDepth` より低いものだけスキップ。山や高層建築の上部を維持したまま真下の地下サブチャンクを削れる。
  2. `terrain.foliageDistance`（0 または 32〜256、既定 `0`）: [TerrainQueueHook.cpp](src/mod/TerrainQueueHook.cpp) で `LevelRendererCamera::_addToRenderChunkQueue`（RVA `0x537dad0`、32 バイトプロローグ検証＋`mov rbx, [rsp+0xE8]` の第 6 引数 `rci` 検証付き）をフック。初回登録時に `TerrainLayers::Alpha()` / `AlphaSeasons()` / `AlphaSingleSide()` の ID をキャッシュし、不透明地形や水を残したまま指定距離以遠の草・花・葉レイヤーだけスキップ。
- GPT-6 Luna 初見レビュー反映: High なし。Medium（`TerrainLayerLOD` の SDK 型明示使用へ更新・`enum class TerrainLayerLOD : uchar` を一次確認）と Low（`modmenu.json` の境界表現調整）を反映。
- 検証: `strontium_tests` 210 チェック、失敗 0。`Strontium.dll` リリースビルド成功（警告なし）。
- 配置: `Minecraft.Windows.exe` 停止確認後、`マイ1.26.60.05インスタンス` へ配置完了（バックアップ `mod-backups\Strontium-20261202-190453`）。SHA-256 一致: `Strontium.dll` `E9CE2D8A406AAE2ABD96D539DBB1D03FF61CBA4912A6590C10BF2E73BBD5B1A7`、`modmenu.json` `FE29A0E050F85052FE0D1A4F70A65FA372CCAADE926425DE10D2F5B07FB17557`。既存 `config.json` は保持。実機確認は未実施。

### 2026-12-02 平地実測結果と射影行列ベースの 5 平面視錐台構築

- 実機結果（`1a54d8f`、`maxBelowDepth: 24`、`foliageDistance: 64`、`maxDistance: 96`）:
  - `.stro stats`: 187 FPS（5.35 ms、`level pre-render 0.58 ms`）。地形キュー 1,103.0 チャンク中、地下 831.0 + 距離 200.0 + 草花レイヤー 117.0 をスキップ。
  - `.stro bench 30`: OFF 148.9 FPS (1% low 104.3, 6.71 ms) / ON 179.0 FPS (1% low 107.0, 5.59 ms)、**+20.2%**（ラウンド別 `+22.0 / +20.0 / +17.9 / +19.1 / +24.3 / +17.8`、外れ値なし）。
  - 発見: `.stro stats` に `off-screen (1p)` と出ており、5 平面視錐台が `1p`（背後のみ）へフォールバックしていた。
- 実装:
  - `src/core/Culling.hpp`: `CameraFrustum::buildFromTan()` と診断コード `failReason`（0=5p ok, 1=pos, 2=fwd, 3=basis, 4=ortho, 5=fov/proj, 6=wide）を追加。
  - `src/mod/RenderHooks.cpp`: `buildCameraFrustum()` で `mWorldSpaceCamera.projectionMatrixStack` の透視射影行列（`P[0][0] = 1/tanH`, `P[1][1] = 1/tanV`、正射影除外チェック付き）を優先利用し、`mRight`/`mUp` 未設定時は `mInverseViewMatrix` 基底へフォールバック。`.stro stats` に `5p` または `1p:r=N` を表示。
- GPT-6 Luna 初見レビュー反映: High なし。Medium（対角型の正射影行列を弾く `P[3][3] == 0` かつ `|P[2][3]| == 1` または `|P[3][2]| == 1` チェック追加）を反映。
- 検証: `strontium_tests` 217 チェック、失敗 0。`Strontium.dll` リリースビルド成功（警告なし）。
- 配置: `Minecraft.Windows.exe` 停止確認後、`マイ1.26.60.05インスタンス` へ配置完了（バックアップ `mod-backups\Strontium-20261202-191941`）。SHA-256 一致: `Strontium.dll` `D5C0897CB91A5E5CBC4E328190D3495372BC298636A10062DC122D4631481942`。既存 `config.json` は保持。実機確認は未実施。
- 2026-12-02 実機確認（`dd94775`、`maxBelowDepth: 48`、`foliageDistance: 96`、`maxDistance: 0`、15 チャンク）: `off-screen (5p)` 有効化を確認。地形 1,021 チャンク中、地下 510 + 草花レイヤー 849 をスキップ。`.stro bench 30`: OFF 146.5 FPS / ON 157.1 FPS（**+7.3%**、全 6 ラウンドプラス）。高所から見下ろすと Y=62 付近の谷底が `maxBelowDepth` で切れる事象を確認。
- 改善: `decideTerrainSubChunk()` の `maxBelowDepth` 基準高度を `min(eyeY, 64.0)` で頭打ちにし、山の上や空中から見下ろしても谷底・海面（Y=62 付近）が欠けないよう修正。テスト 219 チェック、失敗 0。配置完了（バックアップ `mod-backups\Strontium-20261202-193211`）、SHA-256 一致: `Strontium.dll` `0726AF4E3C5A4A6FAFF60FF48FF4DB5F365E5319B739301BFF6317D2771464DE`、`modmenu.json` `E6F7482A787EF9A53C39AFF5A0C771EBD2EC5A2173C868AEF7D903E44074AF35`。実機確認は未実施。

### 2026-12-02 遮蔽レイの距離別アダプティブ `spacing`（予算切れ解消）

- 原因分析: 19:25 の平地ログで `budget hit 7227x`（151 FPS で毎フレーム約 48 体が予算 30,000 を使い切って強制描画）が発生。遠方 64〜96 ブロック先の地下 Mob 1 体あたり `spacing = 0.9` で 50〜64 本のレイ（約 3,000 ステップ）を消費していた。
- 実装: [Occlusion.hpp](src/core/Occlusion.hpp) に `adaptiveBoxSpacing(distSq)`（< 24: `0.9`、24〜48: `1.4`、48〜: `2.2`）と `testBox(..., double spacing = 0.9)` を追加し、[RenderHooks.cpp](src/mod/RenderHooks.cpp) の `occlusionVisible()` から渡すよう変更（既存 4 引数 `testBox` の完全互換維持）。
- GPT-6 Luna 初見レビュー反映: High なし。Medium 指摘（48 ブロック以遠 `2.8` だと 1 ブロック隙間からの抜けリスク・コメント不整合）に対し `2.8 → 2.2`（中距離 `1.6 → 1.4`）へ調整しコメントを仕様と一致させて再テスト・再ビルド済み。
- 検証: `strontium_tests` 226 チェック、失敗 0。`Strontium.dll` リリースビルド成功（警告なし）。
- 配置: `Minecraft.Windows.exe` 停止確認後、`マイ1.26.60.05インスタンス` へ配置完了（バックアップ `mod-backups\Strontium-20261202-194844`）。SHA-256 一致: `Strontium.dll` `E500C368BEFC89D1108803863015C7F1C696668DC80C3650B34CCA364D08598A`。既存 `config.json` は保持。実機確認は未実施。
- 実機確認（`f15df60`、15 チャンク、`maxBelowDepth: 48`、`foliageDistance: 96`、`maxDistance: 0`）:
  - 見た目: 高所から見下ろしても谷底・海面の欠けなし（ユーザー確認）。
  - `.stro stats`: 155 FPS（6.45 ms）。145 体読み込み環境で `budget hit` が前回 `7227x` → **`0x`**（セルテスト `30000 → 10625`）へ解消。99.2 体中 **46.2 体スキップ**（`off-screen (5p)` 36.2 + 遮蔽 8.0 + 距離 2.0）、パーティクル 11.8 中 1.0 スキップ、地形 1,223 チャンク中 地下 55.0 + 草花レイヤー 2,193.0 スキップ。
  - `.stro bench 30`: OFF **144.5 FPS** (1% low 90.7, 6.92 ms) / ON **159.7 FPS** (1% low 98.7, 6.26 ms)、**+10.5%**（ラウンド別 `+9.7 / +11.6 / +10.4 / +7.5 / +11.5 / +12.5`、全ラウンド安定）。

### 2026-12-02 v1.0.0 公開準備（多言語化・README・マニフェスト整備）

- `modmenu.json`: `en_US` / `ja_JP` / `zh_CN` / `zh_TW` の 4 言語対応を完了（JSON 構文検証済み）。
- `README.md` / `README.ja.md` / `README.zh_CN.md`: 実測ベンチマーク・対応環境・既定オン/オフ機能・コマンド・導入手順を 3 言語で整備。
- `manifest.json` / `xmake.lua` / `lip.toml`: バージョンを `1.0.0` に統一、`after_build` で `LICENSE` も `bin/Strontium` に同梱するよう整備。初期設定（`Config.hpp`）は画質維持系のみ既定オン・見た目変更系はすべて既定オフの安全構成を確認。
- 検証: `strontium_tests` 226 チェック、失敗 0。`Strontium` v1.0.0 ビルド成功（`Strontium.dll` SHA-256 `E500C368BEFC89D1108803863015C7F1C696668DC80C3650B34CCA364D08598A`、`modmenu.json` SHA-256 `6A33A1D936221F2C1A97D9D9917CF9B5B5AC5A08FA16E13BAFA3D1A78AF3AB4D`）。
- 残課題（公開実行前の確認）: `assets/icon.png` の用意要否、GitHub リポジトリ（`github.com/sh-ayu/Strontium`）作成・`v1.0.0` タグ・Release ZIP 公開の実行確認。
- 2026-12-02 公開完了:
  - アイコン: 16×16 点対称ドット絵稲妻（深紅全面＋白）を採用し `assets/icon.png` に保存（`0aa9739`、`BE78BC47FCAAA403...`）。
  - リポジトリ: `https://github.com/sh-ayu/Strontium`（public、`main`・`v1.0.0` プッシュ済み）。
  - GitHub Release: `https://github.com/sh-ayu/Strontium/releases/tag/v1.0.0`（`Strontium-client-windows-x64.zip` 添付）。
  - 公開後検証: 公開 URL から ZIP をダウンロードし SHA-256 一致（`89FDE42FAB8825A1D8308EEDE68539005D499335D62E562EA9A39B02D855100F`）および 5 ファイル（`Strontium.dll`, `manifest.json`, `modmenu.json`, `icon.png`, `LICENSE`、PDB なし）を確認。`lip.toml` の `logo` URL も HTTP 200 確認済み。LeviMC カタログ重複なし（Discover 待ち）。
  - ローカルインスタンス（`マイ1.26.60.05インスタンス`）へ `icon.png`, `modmenu.json`, `manifest.json`, `LICENSE` を同期済み。
