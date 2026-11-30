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
- ビルド成功（警告なし）、テスト 102 件成功。DLL SHA-256 `CE4D79F1FE83FF56FD275A3F1F084D46F0355F79AC52944DCB841F7E94A0F80A`。ゲーム起動中のため未配置。

## 2026-11-30 DeepSeek レビュー反映と配置 2 回目

- 反映: 無効化時は「判定を止める → 実行中の呼び出しが終わるのを待つ → フック解除 → 再度待つ」の順にした（解除前に待機）。ベンチの開始と中止はゲームスレッドで実行。座標が ±1e9 を超える対象は判定しない。予算切れになった対象は同じフレーム内で再判定しない。型が不正な config.json は書き換えない。
- 見送り: 分割画面（Windows 版では使えない）。名前タグが残る件（バニラでも壁越しに見える仕様）。
- テスト 108 件成功。DLL ビルド成功（警告なし）。
- 配置: SHA-256 `6D432630CA4BF1B865952A0214098081E4634E78E3586DC44C328199947596A8` でビルド成果物と一致。差し替え前の DLL（`9C4BE35A…`）は `mod-backups\Strontium-20261130-224630`。
- 前回の起動ログ（DLL 9C4BE35A…）: 読み込み、有効化、無効化までエラーなし。ベンチは +6.2%、+335.6%（OFF 18.0 / ON 78.3）、−2.2% と大きくばらつき、計測中にカメラや状況が変わったとみられる。効果の根拠にはしない。
