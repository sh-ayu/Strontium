# Strontium for Android

[日本語](#日本語)

Client-side performance mod for **Minecraft Bedrock 1.26.71.1** on **Android ARM64** with **LeviLauncher**. It stops the game's own GPU timing from blocking the render thread, and skips drawing mobs and items that are too far away or outside the view. Chests and particles can be added in the settings. It does not send anything to servers.

Tested on one phone so far (Xiaomi 13T). Other phones are untested.

## Install

1. Import `Strontium-android-arm64.mcmod` in LeviLauncher and enable it.
2. Start the game and open the Mod Menu → **Strontium**.
3. Press **Use recommended settings**. Nothing is changed until you do this.
4. Press **Measure the effect**, close the menu and stand still for 28 seconds to see what it does on your phone.

## What to expect

**Up to +33 % FPS** (three runs: +22.5 %, +25.2 % and +33.0 %). The table shows the lowest of them. Measured on a Xiaomi 13T (Mali GPU, game limit 120 FPS), standing still in a snowy forest, with the built-in test:

| | Off | On | Change |
| --- | ---: | ---: | ---: |
| **Recommended settings**, average | 97.5 FPS | 119.4 FPS | **+22.5 %** |
| 1 % low | 50.7 FPS | 74.6 FPS | +47 % |
| Frames of 16.7 ms or longer | 139 | 0 | |

The render size was the same in a separate test of the GPU sync option alone (95.2 → 119.2 FPS), so the gain does not come from lower quality. This is one phone in one world. Phones whose GPU driver does not pause here will gain less, and then mostly where many mobs are around. Use the built-in A/B test rather than the FPS counter to judge, because FPS changes by itself from minute to minute.

- **Recommended settings**: the game's blocking GPU timing check is skipped. Mobs beyond 64 blocks, items beyond 40, projectiles beyond 48 and mobs outside the view are skipped. Shadows of skipped mobs may disappear. Players are never skipped.
- **Render scale** (50–100 %) only helps when the GPU is the limit. Text gets blurry too. On a Xiaomi 13T, 50 % made no difference in a snowy forest.
- **Adaptive** shortens the enabled distances while FPS is below your target.
- **Advanced** holds experiments and diagnostics. They are off by default.

## If something goes wrong

- **Reset to defaults** in the menu turns everything off.
- If the game closes within 30 seconds after an optimization starts, that optimization stays off on the next start.
- If you cannot open the menu, disable Strontium in LeviLauncher and restart.
- Other versions of the game are not supported. The mod checks the game build and does nothing if it does not match.
- Do not combine it with other mods that cull mobs or terrain, such as Osmium or LeviBoost.

---

## 日本語

**Minecraft 統合版 1.26.71.1 / Android ARM64 / LeviLauncher** 用の、クライアント専用の軽量化 Mod です。ゲーム自身の GPU 計測が描画を止めるのを防ぎ、遠すぎる、または画面に映っていない Mob やアイテムの描画を省きます。チェストと粒子も設定で追加できます。サーバーには何も送りません。

今のところ動作を確認したのは Xiaomi 13T の1台だけです。

### 入れ方

1. `Strontium-android-arm64.mcmod` を LeviLauncher に取り込み、有効にします。
2. ゲームを起動し、Mod Menu の **Strontium** を開きます。
3. **「おすすめ設定にする」** を押します。押すまでは何も変わりません。
4. **「効果を測る（A/B）」** を押してメニューを閉じ、約28秒動かずに待つと、自分の端末での効果が分かります。

### 効果の目安

**最大 +33%**（3回の計測で +22.5%、+25.2%、+33.0%）。表は、そのうち一番低かった回です。Xiaomi 13T（Mali GPU、ゲームの上限120 FPS）で、雪の森に立ち止まって内蔵の A/B で測った結果です。

| | オフ | オン | 変化 |
| --- | ---: | ---: | ---: |
| **おすすめ設定** 平均 | 97.5 FPS | 119.4 FPS | **+22.5%** |
| 1% Low | 50.7 FPS | 74.6 FPS | +47% |
| 16.7ミリ秒以上かかったフレーム | 139 | 0 | |

GPU の同期待ちだけを比べた別の計測（95.2 → 119.2 FPS）で、描画する解像度が同じことも確認しました。画質を下げて得た差ではありません。ただし、端末1台・1つのワールドの結果です。この待ちが起きない端末では伸びが小さく、主に Mob が多い場所で効きます。
FPS は何もしなくても変動するので、表示中の数字ではなく A/B の結果で判断してください。

- **おすすめ設定**: ゲームの GPU 計測による待ちをなくします。64ブロックより遠い Mob、40ブロックより遠いアイテム、48ブロックより遠い飛び道具、画面に映っていない Mob を省きます。省いた Mob の影が消えることがあります。プレイヤーは省きません。
- **解像度**（50〜100%）: GPU が限界のときだけ軽くなります。文字も粗くなります。Xiaomi 13T の雪の森では、50% にしても変わりませんでした。
- **自動調整**: FPS が目標より低い間だけ、有効にした描画距離を短くします。
- **実験と診断**: 開発用の機能です。初期状態ではすべてオフです。

### 困ったとき

- メニューの「初期設定に戻す」ですべてオフになります。
- 軽量化を始めて30秒以内にゲームが終了すると、次の起動ではその機能が止まります。
- メニューを開けないときは、LeviLauncher で Strontium を無効にして再起動してください。
- ゲームの別バージョンには対応していません。起動時に版を確かめ、違えば何もしません。
- Osmium や LeviBoost など、Mob や地形を省く他の Mod と同時に使わないでください。

MIT License. See [LICENSE](../LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
