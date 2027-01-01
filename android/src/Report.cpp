#include "Runtime.hpp"
namespace mobile {
std::string Runtime::header() const {
    std::string s = "Strontium 1.0.2 / Minecraft 1.26.71.1 arm64 / build-id " + std::string(Build) + "\n";
    for (unsigned i = 0; i < Count; i++)
        s += std::string(targets[i].name) + (address[i] ? "=OK " : "=missing ");
    s += "\nqueueHook=" + std::to_string(queueHook) + " batchHook=" + std::to_string(batchReady) +
         " shadowGuard=" + std::to_string(queueReady) + " camera=" + std::to_string(cameraReady) +
         " recovery=" + std::to_string(guard.recovery) + "\n";
    s += "block=" + std::to_string(blockReady) + " particle=" + std::to_string(particleReady) +
         " terrain=" + std::to_string(terrainReady) + " adaptiveLevel=" + std::to_string(adaptive.level()) + "\n";
    Settings known;
    known.value = settings.value;
    return s + "開始時設定（対応項目のみ） " + known.encode().dump() + "\n" +
           (culling ? "実カリング有効" : "空判定（描画変更なし）") + "\n";
}
std::string Runtime::summary(double span) const {
    double frames = totalFrames ? double(totalFrames) : 1;
    char buf[1600];
    std::snprintf(
        buf, sizeof buf,
        "\n診断まとめ\n%zuフレーム、一括追加%zu件。省略候補%zu件（距離%zu、画面外%zu、遮蔽%zu）、実際の省略%"
        "zu件。\nワールド描画外%zu件、batch不一致%zu件、カメラ取得失敗%zu件。\n1フレーム平均で判定%.3f "
        "ms、計測したエンティティ描画のCPU時間上限は%.3f ms。\n描画・更新・tickの入れ子を除いたCPU時間は%.3f "
        "ms、残りは%.3f "
        "ms。残りには未計測処理や表示待ちも含み、並列実行時は負になる場合があります。GPU時間は取得不可です。\n",
        size_t(totalFrames), size_t(totalQueued), totals.potential(), totals.n(Decision::Distance),
        totals.n(Decision::Outside), totals.n(Decision::Hidden), size_t(totalSkipped), totals.n(Decision::NoWorld),
        totals.n(Decision::BatchMismatch), totals.n(Decision::CameraFailed), totals.decisionNs / 1e6 / frames,
        (totals.queueNs + totals.batchNs + totalDispatch) / 1e6 / frames, totals.accounted(totalLevel) / frames,
        (span - totals.accounted(totalLevel)) / frames);
    std::string text = buf;
    text += totals.worldBatch.describe() + "\n";
    text += "ブロック候補 " + std::to_string(totals.extra.blocks.potential) + " 件、粒子候補 " +
            std::to_string(totals.extra.particles.potential) + " 件。地形の Far 切替候補（64 / 96 / 128） " +
            std::to_string(totals.extra.at64) + " / " + std::to_string(totals.extra.at96) + " / " +
            std::to_string(totals.extra.at128) + " 件。\n";
    if (!queueHook || !batchReady)
        text += "一括経路のフックが不足しており、CPU時間は部分計測です。\n";
    if (!totalQueued || totals.n(Decision::NoWorld) == totalQueued)
        text += "通常ワールドの一括追加を確認できませんでした。省略効果は判定できません。\n";
    if (blocked)
        text += "遮蔽停止 " + reason + "\n";
    return text;
}
} // namespace mobile
