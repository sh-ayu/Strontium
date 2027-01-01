# Strontium for LeviLamina

**Android 版** · [使い方と実測値](https://github.com/sh-ayu/Strontium/blob/v1.0.2/android/README.md#日本語) · Minecraft 1.26.71.1 / ARM64 / LeviLauncher 用。以下は Windows 版の説明です。

[English README (README.md)](README.md) · [简体中文 README (README.zh_CN.md)](README.zh_CN.md)

**Minecraft: Bedrock Edition**（**LeviLamina Client 26.60.x**）向けのネイティブ C++20 クライアント専用軽量化 Mod です。  
壁の裏や画面外にいるエンティティ・ブロックエンティティ・パーティクル・ネームタグの無駄な描画準備と描画を省き、ゲーム内容やサーバー通信には一切手を加えずにフレーム時間を削減します。低スペック PC や高負荷場面向けの任意オプション（地形サブチャンク制限・草花レイヤー制限・視覚省略）も備えています。

気に入ったら、GitHub で Star を付けてもらえると励みになります。

---

## 対応環境

- **Minecraft: Bedrock Edition**: `1.26.60.5`（Windows x64）
- **LeviLamina Client**: `26.60.x`（`26.60.8` クライアント SDK でビルド）
- **ModMenuBE**: 同梱の `modmenu.json` で対応（`en_US` / `ja_JP` / `zh_CN` / `zh_TW`、再起動なしで即時反映）
- **マルチプレイ / 外部サーバー**: 完全クライアント専用。コマンド（`/stro`、`.stro`）はクライアント側で完結し、サーバーへ送信されません。
- **Vibrant Visuals / シェーダー共存**:
  - Vibrant Visuals 有効時は影を保つため、完全に暗い場所（空の光 0 かつブロックの光 0）の隠れたエンティティのみ準備処理をスキップします。
  - **Arke** のシェーダーパック有効時は自動で準備処理スキップを一時停止します。

---

## 主な機能

### 既定で有効（画質劣化なし）
- **5 平面カメラ視錐台カリング**: 背後だけでなく左右・上下の視野外にいるエンティティ・ブロックエンティティ（チェスト・看板・旗等）・パーティクルエミッターを、レイキャストやアニメーション準備の前に即座にスキップします。
- **距離別アダプティブ遮蔽カリング**: 不透明ブロックの裏に隠れたエンティティ・ブロックエンティティをフレームキャッシュ付きレイキャストで判定し、隠れたエンティティのアニメーション／Molang 準備処理まで省きます。
- **距離カリング**: カテゴリごとの描画距離制限（Mob `128`、アイテム・経験値オーブ `64`、飛び道具 `64`、パーティクル `96`。プレイヤーやボスは既定で無制限）。
- **ネームタグ抽出カリング**: すでにカリングされたエンティティのネームタグ抽出を自動で省きます。
- **Windows EcoQoS 無効化**: Windows の電力スロットリングによる減速を防止します（`system.disablePowerThrottling: true`）。

### 任意オプション（既定オフ）
- **同時描画エンティティ上限**（`entityCulling.maxVisibleEntities`）: 近い順に N 体だけ描画し遠い個体を省きます（自分・騎乗物・保護対象は除外）。Mob トラップや低スペック PC 向け。
- **地形サブチャンク制限**（`terrain.*`）:
  - `maxBelowDepth`: `min(現在高度, Y=64) - N` より深い地下サブチャンクだけ省きます（高い山や飛行中でも谷底・海面・山並みを維持）。
  - `maxVerticalDelta`: 上下に N ブロック以上離れたサブチャンクを省きます。
  - `maxDistance`: チャンク読み込みを維持したまま地形の描画距離上限を設けます。
  - `foliageDistance`: 地面・建物・水はそのまま残し、N ブロック以遠の草・花・葉レイヤーだけ省きます。
- **視覚省略オプション**（`visuals.*` / `particleCulling.disableAll`）: 全パーティクル、雨の飛沫更新、空の描画、ネームタグ、エンティティエフェクトパスを個別にオフにできます。

---

## 実測ベンチマーク

Minecraft Bedrock `1.26.60.05`（Windows x64）にて内蔵の交互ベンチマーク（`.stro bench 30`、OFF/ON 6 ラウンド交互計測）で測定した結果です：

| 場面・設定 | OFF | ON | 変化 |
| --- | ---: | ---: | ---: |
| **壁越しの Mob 密集**（既定設定・画質維持） | `142.9 FPS`（1% low `92.9`） | `160.2 FPS`（1% low `98.6`） | **`+12.1%`** |
| **Vibrant Visuals・暗い洞窟**（既定設定） | `100.2 FPS`（1% low `59.4`） | `110.6 FPS`（1% low `62.2`） | **`+10.4%`** |
| **平地・山岳（15 チャンクそのまま）**（`maxBelowDepth: 48`、`foliageDistance: 96`） | `144.5 FPS`（1% low `90.7`） | `159.7 FPS`（1% low `98.7`） | **`+10.5%`** |
| **平地・地形制限併用**（`maxBelowDepth: 24`、`maxDistance: 96`、`foliageDistance: 64`） | `148.9 FPS`（1% low `104.3`） | `179.0 FPS`（1% low `107.0`） | **`+20.2%`** |
| **開けた場所・Mob 少**（既定設定・画質維持） | `121.9 FPS` | `121.7 FPS` | `-0.2%`（誤差範囲） |

> 効果は画面外・壁裏のエンティティ数や地下・遠方チャンク量に依存します。

---

## インストール方法

### Lip（LeviMC）から導入
```bash
lip install github.com/sh-ayu/Strontium
```

### 手動導入
1. Minecraft Bedrock `1.26.60.5` 向けに **LeviLamina Client**（`26.60.x`）を導入します。
2. GitHub Releases から `Strontium-client-windows-x64.zip` をダウンロードします。
3. 中の `Strontium` フォルダを `<インスタンス>/mods/Strontium/` に配置します。
4. ゲームを起動すると `mods/Strontium/config/config.json` が自動生成されます。

---

## コマンド

`/`・`.` のどちらでも実行でき（`/stro`、`.stro` 等）、すべてローカルで処理されます：

| コマンド | 動作 |
| --- | --- |
| `/stro` または `/stro status` | 現在の有効状態と設定概要を表示 |
| `/stro on` / `/stro off` / `/stro toggle` | このセッション中のみ一時的にオン／オフ切替 |
| `/stro reload` | `config.json` を再読み込み |
| `/stro stats` | カリング数・処理時間・RenderDragon 統計を表示＆ログ出力 |
| `/stro bench [秒数]` | OFF/ON 交互ベンチマークを実行（既定 `30` 秒） |
| `/stro diagnose [秒数]` | 統計＋UI 計測＋サンプリングプロファイルを一括取得 |

---

## ライセンス

MIT License — 詳細は [LICENSE](LICENSE) を参照してください。
