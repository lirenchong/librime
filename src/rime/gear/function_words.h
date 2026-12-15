// Copyright RIME Developers
// Distributed under the BSD License
#ifndef RIME_FUNCTION_WORDS_H_
#define RIME_FUNCTION_WORDS_H_

#include <string_view>
#include <unordered_map>

namespace rime {

// Roles describe possible compositions, not a POS tagger or a new dictionary.
// A lexical use of the same spelling remains valid and keeps its model score.
enum FunctionWordRole : unsigned {
  kBeforePhrase = 1,
  kAfterPhrase = 2,
  kNegation = 4,
  kAspect = 8,
  kFrequency = 16,
  kScope = 32,
  kDegree = 64,
  kRelation = 128,
  kParticle = 256,
  kComplement = 512,
  kModal = 1024,
  kConjunction = 2048,
};

inline unsigned FunctionWordRoles(std::string_view word) {
  struct Group {
    unsigned roles;
    std::string_view words;
  };
  // Single source for the finite, extensible inventory. Repeated spellings
  // acquire multiple roles. Traditional forms are necessary before simplifiers.
  static const Group groups[] = {
      {kBeforePhrase | kNegation,
       "不 没 沒 没有 沒有 没能 沒能 未 未曾 未能 并不 並不 并非 並非 别 別 不要 勿 莫"},
      {kBeforePhrase | kAspect,
       "已 已经 已經 曾 曾经 曾經 刚 剛 刚刚 剛剛 才 正 正在 还 還 仍 仍然 尚 尚未 将 將 将要 將要 即将 即將 就要"},
      {kBeforePhrase | kAspect | kDegree, "逐渐 逐漸 渐渐 漸漸 逐步"},
      {kAfterPhrase | kAspect, "了 着 著 过 過"},
      {kBeforePhrase | kFrequency,
       "常 常常 经常 經常 时常 時常 往往 总 總 总是 總是 一直 一向 从来 從來 有时 有時 偶尔 偶爾 再 又"},
      {kBeforePhrase | kScope,
       "也 都 只 仅 僅 仅仅 僅僅 只是 至少 至多 一共 分别 分別 各自 逐一"},
      {kBeforePhrase | kDegree,
       "很 更 最 太 非常 十分 特别 特別 尤其 极其 極其 稍 稍微 有点 有點 有些 比较 比較 相当 相當 不太 不够 不夠 足够 足夠 几乎 幾乎 差点 差點 差一点 差一點 完全 基本 大概 大约 大約 可能 也许 也許 或许 或許 确实 確實 的确 的確 竟然 居然 当然 當然"},
      {kBeforePhrase | kRelation, "被 把 让 讓 使 给 給 由"},
      {kBeforePhrase | kAfterPhrase | kRelation,
       "对 對 对于 對於 向 往 朝 在 于 於 从 從 自 自从 自從 到 至 直到 为 為 爲 为了 為了 爲了 因 因为 因為 由于 由於 与 與 和 跟 同 比 按照 根据 根據 关于 關於 通过 通過 经过 經過 随着 隨著"},
      {kAfterPhrase | kParticle, "的 地 得 吗 嗎 呢 吧 啊 呀"},
      {kAfterPhrase | kComplement,
       "完 好 成 掉 住 开 開 上 下 起 出 进 進 回 过 過 来 來 去 到 见 見 懂 清 透 光 起来 起來 下去 下来 下來 出来 出來 进去 進去 回来 回來 过去 過去 过来 過來 上来 上來 出去"},
      {kBeforePhrase | kModal,
       "能 能够 能夠 能否 可以 可否 会 會 要 想 愿意 願意 肯 敢 该 該 应该 應該 应当 應當 需要 可能 必须 必須 务必 務必"},
      {kBeforePhrase | kConjunction,
       "并 並 并且 並且 而 而且 但 但是 却 卻 不过 不過 如果 若 只要 只有 就 才 虽然 雖然 即使 也 既然 那么 那麼 所以 因此 于是 於是"},
  };
  static const auto inventory = [] {
    std::unordered_map<std::string_view, unsigned> result;
    for (const auto& group : groups) {
      auto rest = group.words;
      while (!rest.empty()) {
        auto end = rest.find(' ');
        result[rest.substr(0, end)] |= group.roles;
        if (end == std::string_view::npos)
          break;
        rest.remove_prefix(end + 1);
      }
    }
    return result;
  }();
  auto found = inventory.find(word);
  return found == inventory.end() ? 0 : found->second;
}

}  // namespace rime
#endif  // RIME_FUNCTION_WORDS_H_
