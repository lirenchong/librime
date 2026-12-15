//
// Copyright RIME Developers
// Distributed under the BSD License
//
// simplistic sentence-making
//
// 2011-10-06 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <filesystem>
#include <functional>
#include <mutex>
#include <opencc/SimpleConverter.hpp>
#include <utf8.h>
#include <rime/candidate.h>
#include <rime/config.h>
#include <rime/deployer.h>
#include <rime/service.h>
#include <rime/dict/vocabulary.h>
#include <rime/gear/function_words.h>
#include <rime/gear/grammar.h>
#include <rime/gear/poet.h>

namespace rime {

// internal data structure used during the sentence making process.
// the output line of the algorithm is transformed to an<Sentence>.
struct Line {
  // be sure the pointer to predecessor Line object is stable. it works since
  // pointer to values stored in std::map and std::unordered_map are stable.
  const Line* predecessor;
  // as long as the word graph lives, pointers to entries are valid.
  const DictEntry* entry;
  size_t end_pos;
  double weight;

  static const Line kEmpty;

  bool empty() const { return !predecessor && !entry; }

  const string& last_word() const {
    static const string kEmpty;
    return entry ? entry->text : kEmpty;
  }

  struct Components {
    vector<const Line*> lines;

    Components(const Line* line) {
      for (const Line* cursor = line; !cursor->empty();
           cursor = cursor->predecessor) {
        lines.push_back(cursor);
      }
    }

    decltype(lines.crbegin()) begin() const { return lines.crbegin(); }
    decltype(lines.crend()) end() const { return lines.crend(); }
  };

  Components components() const { return Components(this); }

  size_t functional_connections() const {
    size_t count = 0;
    const DictEntry* previous = nullptr;
    bool complement_after_phrase = false;
    for (const auto* component : components()) {
      const auto* current = component->entry;
      if (current && current->code.size() > 2 &&
          !FunctionWordRoles(current->text)) {
        // A stored phrase may already include a suffix (e.g. 定位到).
        // Splitting that same surface form must not earn extra diversity.
        auto suffix = current->text.end();
        for (size_t length = 1;
             length <= 2 && length + 1 < current->code.size() &&
                 suffix != current->text.begin();
             ++length) {
          utf8::prior(suffix, current->text.begin());
          if (FunctionWordRoles(std::string_view(
                  &*suffix, current->text.end() - suffix)) &
              kAfterPhrase) {
            ++count;
            break;
          }
        }
        // The dictionary can instead attach a relation or particle to its
        // object (e.g. 定位 + 到哪里, 处理完 + 的问题, 部署 + 的服务).
        // Recognize the same boundary in that segmentation.
        if (previous &&
            ((previous->code.size() > 1 &&
              !FunctionWordRoles(previous->text)) ||
             complement_after_phrase)) {
          auto prefix = current->text.begin();
          utf8::next(prefix, current->text.end());
          const unsigned lead_roles = FunctionWordRoles(std::string_view(
              current->text.data(), prefix - current->text.begin()));
          if (complement_after_phrase
                  ? (lead_roles & (kParticle | kAspect))
                  : (lead_roles & (kRelation | kParticle)))
            ++count;
        }
      }
      bool next_complement_after_phrase = false;
      if (previous && current) {
        auto left = FunctionWordRoles(previous->text);
        auto right = FunctionWordRoles(current->text);
        // Require an adjacent dictionary phrase, not isolated common letters
        // or a chain made only of function words. A prefix such as 被 does not
        // establish that the following dictionary phrase is a verb: promoting
        // 被 + 好工作 would damage the valid 备好工作 alternative. Prefix roles
        // stay in the inventory but need lexical evidence before promotion.
        if ((right & kAfterPhrase) && !left && previous->code.size() > 1) {
          ++count;
          next_complement_after_phrase = (right & kComplement) != 0;
        } else if (complement_after_phrase && (right & (kParticle | kAspect))) {
          // A split verb + result complement + particle/aspect chain
          // (e.g. 未整理 + 完 + 的) carries the same grammatical connection as
          // a stored verb-complement phrase + particle (处理完 + 的).
          ++count;
        }
      }
      complement_after_phrase = next_complement_after_phrase;
      previous = current;
    }
    return count;
  }

  string context() const {
    // look back 2 words
    return empty() ? string()
           : !predecessor || predecessor->empty()
               ? last_word()
               : predecessor->last_word() + last_word();
  }

  vector<size_t> word_lengths() const {
    vector<size_t> lengths;
    size_t last_end_pos = 0;
    for (const auto* c : components()) {
      lengths.push_back(c->end_pos - last_end_pos);
      last_end_pos = c->end_pos;
    }
    return lengths;
  }
};

const Line Line::kEmpty{nullptr, nullptr, 0, 0.0};

// The grammar is usually Traditional while many dictionary phrases are
// Simplified. Used only for boundary evidence and script-equivalent slot
// accounting; it never changes a score input or the displayed text.
// Return a shared reference so existing Poet instances stay valid even if
// data directories change and reload a new converter.
static an<const opencc::SimpleConverter> TraditionalConverter() {
  static std::mutex mutex;
  static path loaded_user_dir;
  static path loaded_shared_dir;
  static bool initialized = false;
  static an<const opencc::SimpleConverter> converter;
  const auto& deployer = Service::instance().deployer();
  std::lock_guard<std::mutex> lock(mutex);
  if (initialized && loaded_user_dir == deployer.user_data_dir &&
      loaded_shared_dir == deployer.shared_data_dir) {
    return converter;
  }
  initialized = true;
  loaded_user_dir = deployer.user_data_dir;
  loaded_shared_dir = deployer.shared_data_dir;
  converter.reset();
  for (auto dir : {loaded_user_dir, loaded_shared_dir}) {
    auto config = (dir / "opencc") / "s2t.json";
    if (std::filesystem::exists(config)) {
      try {
        converter =
            std::make_shared<const opencc::SimpleConverter>(config.u8string());
        break;
      } catch (...) {
      }
    }
  }
  return converter;
}

static const string& CachedCanonicalWord(
    const string& word,
    const opencc::SimpleConverter* converter,
    hash_map<string, string>& cache) {
  if (!converter || word.empty())
    return word;
  auto it = cache.find(word);
  if (it != cache.end())
    return it->second;
  if (cache.size() >= 4096)
    cache.clear();
  return cache.emplace(word, converter->Convert(word)).first->second;
}

// Octagram rewards a sentence-final word by how often that word alone ends a
// sentence. For a single character this ignores what precedes it: 服 often
// ends sentences (衣服), so 维修|服 outranked 未|修复, and 页数|如 outranked
// 也|输入. When the model has never seen the preceding character directly
// before it, keep only the end evidence that the actual tail supports.
// Aspect markers also use contextual end evidence within the model's window;
// other phrase-final function words keep their end bonus.
static double EvaluateEdge(const string& context,
                           const DictEntry& entry,
                           bool is_rear,
                           Grammar* grammar,
                           const string& last_word,
                           const opencc::SimpleConverter* converter,
                           hash_map<string, string>& s2t_cache) {
  const double score = Grammar::Evaluate(context, entry.text, entry.weight,
                                         is_rear, grammar);
  const string& word = entry.text;
  const auto roles = FunctionWordRoles(word);
  const bool aspect = (roles & kAfterPhrase) && (roles & kAspect);
  if (!is_rear || !grammar || context.empty() ||
      utf8::distance(word.begin(), word.end()) != 1 ||
      ((roles & kAfterPhrase) && !aspect))
    return score;
  // Gradual modifiers select a changing predicate. Other prefixes also admit
  // names or times (通知小王了 / 已经九点了); keep their original context.
  if (aspect && utf8::distance(context.begin(), context.end()) > 2) {
    if (last_word.empty() ||
        utf8::distance(last_word.begin(), last_word.end()) > 2)
      return score;
    const auto prefix = context.substr(0, context.size() - last_word.size());
    const auto prefix_roles = FunctionWordRoles(prefix);
    if (!(prefix_roles & kBeforePhrase) || !(prefix_roles & kAspect) ||
        !(prefix_roles & kDegree))
      return score;
  }
  const double rear = score - entry.weight;
  const double inner = grammar->Query(context, word, false);
  if (rear <= inner)
    return score;  // the end bonus did not decide this edge
  if (!converter)
    return score;
  if (!aspect) {
    auto last = context.end();
    utf8::prior(last, context.begin());
    const string previous(last, context.end());
    // An empty context returns the grammar's "no collocation" value.
    const double unseen = grammar->Query(string(), word, false);
    if (grammar->Query(previous, word, false) > unseen)
      return score;
    const string& converted =
        CachedCanonicalWord(previous, converter, s2t_cache);
    if (converted != previous && grammar->Query(converted, word, false) > unseen)
      return score;
  }
  // The model's own back-off for "$" after the real tail, e.g. 维修服$.
  const double tail = grammar->Query(context + word, "$", false);
  return entry.weight + std::max(inner, std::min(rear, tail));
}

// True when a same-code entry differs from the original only in its last
// character, and that character is a prefix function word replacing a
// non-prefix one: 为→未, or within a stored phrase 请在→请再. The beam keeps
// only the last two words, so 请再|保存|一次 merges into 请在|保存|一次 and
// must be offered again. A swap at the start of a phrase (夜晚→也晚) is not a
// prefix of the following word and is not offered.
static bool SwapsInPrefix(const DictEntry& original, const DictEntry& entry) {
  constexpr unsigned kPrefixRoles = kNegation | kAspect | kFrequency | kScope;
  const auto length =
      utf8::distance(original.text.begin(), original.text.end());
  if (original.code.size() != static_cast<size_t>(length) ||
      utf8::distance(entry.text.begin(), entry.text.end()) != length)
    return false;
  auto a = original.text.end(), b = entry.text.end();
  utf8::prior(a, original.text.begin());
  utf8::prior(b, entry.text.begin());
  if (original.text.compare(0, a - original.text.begin(), entry.text, 0,
                            b - entry.text.begin()) != 0)
    return false;
  const auto from = FunctionWordRoles(string(a, original.text.end()));
  const auto to = FunctionWordRoles(string(b, entry.text.end()));
  return (to & kBeforePhrase) && (to & kPrefixRoles) && !(from & kPrefixRoles);
}

inline static Grammar* create_grammar(Config* config) {
  if (auto* grammar = Grammar::Require("grammar")) {
    return grammar->Create(config);
  }
  return nullptr;
}

Poet::Poet(const Language* language, Config* config, Compare compare)
    : language_(language),
      grammar_(create_grammar(config)),
      compare_(compare),
      converter_(TraditionalConverter()) {}

Poet::~Poet() {}

bool Poet::CompareWeight(const Line& one, const Line& other) {
  return one.weight < other.weight;
}

// returns true if one is less than other.
bool Poet::LeftAssociateCompare(const Line& one, const Line& other) {
  if (one.weight < other.weight)
    return true;
  if (one.weight == other.weight) {
    auto one_word_lens = one.word_lengths();
    auto other_word_lens = other.word_lengths();
    // less words is more favorable
    if (one_word_lens.size() > other_word_lens.size())
      return true;
    if (one_word_lens.size() == other_word_lens.size()) {
      return std::lexicographical_compare(
          one_word_lens.begin(), one_word_lens.end(), other_word_lens.begin(),
          other_word_lens.end());
    }
  }
  return false;
}

// Grammar evaluates the last two words. Histories with the same final word
// but different preceding words are not interchangeable at the next edge.
using LineCandidates = hash_map<string, Line>;

using UpdateLineCandidate = function<void(const Line& candidate)>;

struct BeamSearch {
  using State = LineCandidates;

  static constexpr int kMaxLineCandidates = 7;
  static constexpr size_t kMaxFinalLines = kMaxLineCandidates * 2;

  static void Initiate(State& initial_state) {
    initial_state.emplace("", Line::kEmpty);
  }

  static string LineText(const Line* line) {
    string text;
    for (const auto* component : line->components())
      text += component->last_word();
    return text;
  }

  static vector<const Line*> Candidates(const State& state,
                                        Poet::Compare compare) {
    vector<const Line*> ranked;
    for (const auto& item : state)
      ranked.push_back(&item.second);
    std::sort(ranked.begin(), ranked.end(),
              [&](const Line* a, const Line* b) { return compare(*b, *a); });
    vector<const Line*> result;
    set<string> endings;
    // Preserve the original beam's lexical breadth: seven histories ending
    // in the same word must not crowd out every different continuation.
    for (const auto* line : ranked) {
      if (endings.insert(line->last_word()).second)
        result.push_back(line);
      if (result.size() == kMaxLineCandidates)
        break;
    }
    // Spare slots retain distinct two-word histories, not duplicate paths.
    for (const auto* line : ranked) {
      if (result.size() == kMaxLineCandidates)
        break;
      if (std::find(result.begin(), result.end(), line) == result.end())
        result.push_back(line);
    }
    std::sort(result.begin(), result.end(),
              [&](const Line* a, const Line* b) { return compare(*b, *a); });
    return result;
  }

  static void ForEachCandidate(const State& state,
                               Poet::Compare compare,
                               UpdateLineCandidate update) {
    auto top_candidates = Candidates(state, compare);
    for (const auto* candidate : top_candidates) {
      update(*candidate);
    }
  }

  static Line& BestLineToUpdate(State& state, const Line& new_line) {
    // Keep the word boundary: AB+C and A+BC score the same immediate text,
    // but their contexts differ after the next word is appended.
    auto key = new_line.predecessor ? new_line.predecessor->last_word() : string();
    key.push_back('\0');
    key += new_line.last_word();
    return state[key];
  }

  static vector<const Line*> FinalLines(
      const State& final_state,
      Poet::Compare compare,
      const opencc::SimpleConverter* converter,
      hash_map<string, string>& canon_word_cache,
      vector<bool>* compositional_flags = nullptr) {
    // Keep the top two distinct canonical readings, then preserve lexical
    // breadth across up to kMaxLineCandidates distinct canonical endings, and
    // retain runner-up prefixes for those endings (e.g. 别听瞎扯 beside
    // 别停瞎扯). Script variants that differ in raw glyph (e.g. 后滿 beside
    // 後滿, 把他打開 beside 把他打开) are deferred rather than discarded so
    // Traditional display retains distinct glyphs without starving recall.
    vector<const Line*> ranked;
    ranked.reserve(final_state.size());
    for (const auto& item : final_state)
      ranked.push_back(&item.second);
    std::sort(ranked.begin(), ranked.end(),
              [&](const Line* a, const Line* b) { return compare(*b, *a); });
    vector<const Line*> result;
    result.reserve(kMaxFinalLines);
    if (compositional_flags) {
      compositional_flags->clear();
      compositional_flags->reserve(kMaxFinalLines);
    }
    hash_set<string> raw_texts;
    hash_set<string> canon_texts;
    struct EndingInfo {
      int count = 0;
      size_t max_connections = 0;
      bool added_compositional = false;
      size_t best_comp_idx = 0;
      size_t best_comp_conns = 0;
    };
    hash_map<string, EndingInfo> ending_counts;
    vector<size_t> deferred_raw_variants;
    auto push_result = [&](const Line* line, bool is_compositional) {
      result.push_back(line);
      if (compositional_flags)
        compositional_flags->push_back(is_compositional);
    };
    auto build_texts = [&](const Line* line, string& raw, string& canon) {
      raw.clear();
      canon.clear();
      for (const auto* component : line->components()) {
        const string& word = component->last_word();
        raw += word;
        if (converter)
          canon += CachedCanonicalWord(word, converter, canon_word_cache);
      }
      if (!converter)
        canon = raw;
    };
    auto accept = [&](size_t idx, const string& raw, const string& canon,
                      const string& end_key) {
      const auto* line = ranked[idx];
      push_result(line, false);
      raw_texts.insert(raw);
      canon_texts.insert(canon);
      auto& info = ending_counts[end_key];
      const size_t conns = line->functional_connections();
      if (info.count == 0 || conns > info.max_connections)
        info.max_connections = conns;
      ++info.count;
    };
    string raw;
    string canon;
    // Pass 1: strongest two distinct canonical readings. Defer top raw-distinct
    // script variants (e.g. 后滿, 把他打開, 別停下車) so Traditional display
    // does not lose them.
    for (size_t idx = 0; idx < ranked.size() && result.size() < 2; ++idx) {
      const auto* line = ranked[idx];
      build_texts(line, raw, canon);
      if (raw_texts.count(raw))
        continue;
      if (canon_texts.count(canon)) {
        if (deferred_raw_variants.size() < 2)
          deferred_raw_variants.push_back(idx);
        continue;
      }
      accept(idx, raw, canon,
             CachedCanonicalWord(line->last_word(), converter,
                                 canon_word_cache));
    }
    // Pass 2: best reading for up to kMaxLineCandidates distinct endings.
    // Filter by ending key first to avoid constructing full strings for most
    // lines in final_state. Never retain a reference into canon_word_cache
    // across build_texts(), which may clear the cache at its entry cap.
    for (size_t idx = 0;
         idx < ranked.size() && ending_counts.size() < kMaxLineCandidates &&
         result.size() < kMaxFinalLines;
         ++idx) {
      const auto* line = ranked[idx];
      if (ending_counts.find(CachedCanonicalWord(
              line->last_word(), converter, canon_word_cache)) !=
          ending_counts.end())
        continue;
      build_texts(line, raw, canon);
      if (raw_texts.count(raw) || canon_texts.count(canon))
        continue;
      accept(idx, raw, canon,
             CachedCanonicalWord(line->last_word(), converter,
                                 canon_word_cache));
    }
    // Reserve up to two trailing slots when top raw-distinct script variants
    // were deferred.
    const size_t canonical_limit =
        kMaxFinalLines - std::min<size_t>(deferred_raw_variants.size(), 2);
    // Pass 3a: when the winning reading has zero functional connections (e.g.
    // stored homophone phrases 玩的/晚的 crowding out 完+的), retain the
    // strongest compositional reading for up to kMaxCompositionalEndings
    // selected zero-connection endings within a bounded prefix of ranked.
    // Running this before generic runner-ups keeps valid compositional
    // readings under homophone endings (e.g. 任务 beside 人物, 实践 beside
    // 时间/事件) instead of spending their second slot on another flat phrase.
    if (!result.empty() && result.front()->functional_connections() == 0 &&
        result.size() < canonical_limit) {
      const string winner_end_key = CachedCanonicalWord(
          result.front()->last_word(), converter, canon_word_cache);
      const size_t compositional_scan_limit =
          std::min<size_t>(ranked.size(), 32);
      bool any_comp_found = false;
      for (size_t idx = 0; idx < compositional_scan_limit; ++idx) {
        const auto* line = ranked[idx];
        auto it = ending_counts.find(CachedCanonicalWord(
            line->last_word(), converter, canon_word_cache));
        if (it == ending_counts.end() || it->second.max_connections > 0)
          continue;
        const size_t conns = line->functional_connections();
        if (conns > it->second.best_comp_conns) {
          it->second.best_comp_conns = conns;
          it->second.best_comp_idx = idx;
          any_comp_found = true;
        }
      }
      if (any_comp_found) {
        struct CompositionalPick {
          hash_map<string, EndingInfo>::iterator it;
          bool is_winner = false;
        };
        vector<CompositionalPick> picks;
        picks.reserve(ending_counts.size());
        for (auto it = ending_counts.begin(); it != ending_counts.end(); ++it) {
          if (it->second.best_comp_conns > 0) {
            picks.push_back({it, it->first == winner_end_key});
          }
        }
        std::sort(picks.begin(), picks.end(),
                  [](const CompositionalPick& a, const CompositionalPick& b) {
                    if (a.is_winner != b.is_winner)
                      return a.is_winner;
                    if (a.it->second.best_comp_conns !=
                        b.it->second.best_comp_conns) {
                      return a.it->second.best_comp_conns >
                             b.it->second.best_comp_conns;
                    }
                    return a.it->second.best_comp_idx <
                           b.it->second.best_comp_idx;
                  });
        constexpr size_t kMaxCompositionalEndings = 3;
        size_t added_compositional = 0;
        for (const auto& pick : picks) {
          if (result.size() >= canonical_limit ||
              added_compositional >= kMaxCompositionalEndings)
            break;
          auto& info = pick.it->second;
          if (info.added_compositional)
            continue;
          const size_t pick_idx = info.best_comp_idx;
          const auto* line = ranked[pick_idx];
          build_texts(line, raw, canon);
          if (raw_texts.count(raw))
            continue;
          if (canon_texts.count(canon)) {
            if (pick_idx < 8 && deferred_raw_variants.size() < 2)
              deferred_raw_variants.push_back(pick_idx);
            continue;
          }
          push_result(line, true);
          raw_texts.insert(raw);
          canon_texts.insert(canon);
          info.max_connections = info.best_comp_conns;
          ++info.count;
          info.added_compositional = true;
          ++added_compositional;
        }
      }
    }
    // Pass 3b: runner-up prefix for each remaining already-selected ending.
    size_t remaining_runner_ups = 0;
    for (const auto& kv : ending_counts) {
      if (kv.second.count < 2)
        ++remaining_runner_ups;
    }
    for (size_t idx = 0;
         idx < ranked.size() && result.size() < canonical_limit &&
         remaining_runner_ups > 0;
         ++idx) {
      const auto* line = ranked[idx];
      auto it = ending_counts.find(CachedCanonicalWord(
          line->last_word(), converter, canon_word_cache));
      if (it == ending_counts.end() || it->second.count >= 2)
        continue;
      build_texts(line, raw, canon);
      if (raw_texts.count(raw))
        continue;
      if (canon_texts.count(canon)) {
        if (idx < 8 && deferred_raw_variants.size() < 2)
          deferred_raw_variants.push_back(idx);
        continue;
      }
      push_result(line, false);
      raw_texts.insert(raw);
      canon_texts.insert(canon);
      const size_t conns = line->functional_connections();
      if (conns > it->second.max_connections)
        it->second.max_connections = conns;
      ++it->second.count;
      --remaining_runner_ups;
    }
    // Pass 4: append deferred raw-distinct script variants (for Traditional
    // display) in spare slots without adding new endings or crowding Pass 1-3.
    for (size_t idx : deferred_raw_variants) {
      if (result.size() >= kMaxFinalLines)
        break;
      const auto* line = ranked[idx];
      raw = LineText(line);
      if (raw_texts.insert(raw).second)
        push_result(line, false);
    }
    // When few endings exist (e.g. a single ending with three distinct prefixes
    // such as 我和她说了 / 我和他说了 / 我和它说了), fill spare primary slots up
    // to kMaxLineCandidates for already-selected endings.
    if (result.size() < kMaxLineCandidates) {
      for (size_t idx = 0;
           idx < ranked.size() && result.size() < kMaxLineCandidates; ++idx) {
        const auto* line = ranked[idx];
        if (ending_counts.find(CachedCanonicalWord(
                line->last_word(), converter, canon_word_cache)) ==
            ending_counts.end())
          continue;
        raw = LineText(line);
        if (raw_texts.insert(raw).second)
          push_result(line, false);
      }
    }
    return result;
  }
};

struct DynamicProgramming {
  using State = Line;

  static void Initiate(State& initial_state) { initial_state = Line::kEmpty; }

  static void ForEachCandidate(const State& state,
                               Poet::Compare compare,
                               UpdateLineCandidate update) {
    update(state);
  }

  static Line& BestLineToUpdate(State& state, const Line& new_line) {
    return state;
  }

  static vector<const Line*> FinalLines(const State& final_state,
                                        Poet::Compare compare,
                                        const opencc::SimpleConverter*,
                                        hash_map<string, string>&,
                                        vector<bool>* compositional_flags = nullptr) {
    if (compositional_flags) {
      compositional_flags->assign(1, false);
    }
    return {&final_state};
  }
};

template <class Strategy>
vector<an<Sentence>> Poet::MakeSentencesWithStrategy(
    const WordGraph& graph,
    size_t total_length,
    const string& preceding_text) {
  map<int, typename Strategy::State> states;
  Strategy::Initiate(states[0]);
  for (const auto& sv : graph) {
    size_t start_pos = sv.first;
    if (states.find(start_pos) == states.end())
      continue;
    DLOG(INFO) << "start pos: " << start_pos;
    const auto& source_state = states[start_pos];
    const auto update = [this, &states, &sv, start_pos, total_length,
                         &preceding_text](const Line& candidate) {
      for (const auto& ev : sv.second) {
        size_t end_pos = ev.first;
        if (start_pos == 0 && end_pos == total_length)
          continue;  // exclude single word from the result
        DLOG(INFO) << "end pos: " << end_pos;
        bool is_rear = end_pos == total_length;
        auto& target_state = states[end_pos];
        // extend candidates with dict entries on a valid edge.
        const DictEntryList& entries = ev.second;
        for (const auto& entry : entries) {
          const string& context =
              candidate.empty() ? preceding_text : candidate.context();
          double weight = candidate.weight +
                          EvaluateEdge(context, *entry, is_rear, grammar_.get(),
                                       candidate.last_word(), converter_.get(),
                                       s2t_cache_);
          Line new_line{&candidate, entry.get(), end_pos, weight};
          Line& best = Strategy::BestLineToUpdate(target_state, new_line);
          if (best.empty() || compare_(best, new_line)) {
            DLOG(INFO) << "updated line ending at " << end_pos
                       << " with text: ..." << new_line.last_word()
                       << " weight: " << new_line.weight;
            best = new_line;
          }
        }
      }
    };
    Strategy::ForEachCandidate(source_state, compare_, update);
  }
  auto found = states.find(total_length);
  if (found == states.end() || found->second.empty())
    return {};
  vector<an<Sentence>> sentences;
  vector<vector<double>> cumulative_weights;
  vector<bool> sentence_compositional;
  hash_set<string> texts;
  vector<bool> line_compositional;
  auto lines = Strategy::FinalLines(found->second, compare_, converter_.get(),
                                    s2t_cache_, &line_compositional);
  // Keep the model's first choice and its score unchanged. Within the retained
  // paths, offer the strongest compositional alternative in the second slot
  // rather than filling the first slots with one lexical segmentation. This is
  // candidate diversity, not a frequency bonus for every function word.
  if (lines.size() > 2) {
    size_t best_connections = lines.front()->functional_connections();
    size_t best_idx = lines.size();
    for (size_t i = 1; i < lines.size(); ++i) {
      const size_t conns = lines[i]->functional_connections();
      if (conns > best_connections) {
        best_connections = conns;
        best_idx = i;
      }
    }
    if (best_idx < lines.size()) {
      std::rotate(lines.begin() + 1, lines.begin() + best_idx,
                  lines.begin() + best_idx + 1);
      if (line_compositional.size() == lines.size()) {
        std::rotate(line_compositional.begin() + 1,
                    line_compositional.begin() + best_idx,
                    line_compositional.begin() + best_idx + 1);
      }
    }
  }
  sentences.reserve(lines.size());
  cumulative_weights.reserve(lines.size());
  sentence_compositional.reserve(lines.size());
  for (size_t idx = 0; idx < lines.size(); ++idx) {
    const auto* line = lines[idx];
    auto sentence = New<Sentence>(language_);
    vector<double> weights;
    for (const auto* c : line->components()) {
      if (c->entry) {
        sentence->Extend(*c->entry, c->end_pos, c->weight);
        weights.push_back(c->weight);
      }
    }
    if (texts.insert(sentence->text()).second) {
      sentences.push_back(sentence);
      cumulative_weights.push_back(std::move(weights));
      sentence_compositional.push_back(idx < line_compositional.size() &&
                                       line_compositional[idx]);
    }
  }
  constexpr size_t kMaxSentences = BeamSearch::kMaxFinalLines;
  // Replacing component replace_idx can only affect the two-word grammar
  // context of edges [replace_idx, replace_idx + 2]. Reuse exact original
  // cumulative weights before replace_idx and exact edge deltas after
  // replace_idx + 2 so long sentences avoid redundant grammar queries.
  auto build_alternative = [&](size_t s_idx, size_t replace_idx,
                               const DictEntry& replacement) {
    const auto& sentence = sentences[s_idx];
    const auto& components = sentence->components();
    const auto& orig_weights = cumulative_weights[s_idx];
    auto alternative = New<Sentence>(language_);
    double weight = 0;
    size_t position = 0;
    const size_t recompute_end =
        std::min(components.size(), replace_idx + 3);
    for (size_t j = 0; j < components.size(); ++j) {
      const auto& part = j == replace_idx ? replacement : components[j];
      position += sentence->word_lengths()[j];
      if (j < replace_idx) {
        weight = orig_weights[j];
      } else if (j < recompute_end) {
        const string& prev1 =
            j == 0 ? preceding_text
                   : (j - 1 == replace_idx ? replacement.text
                                           : components[j - 1].text);
        string context = prev1;
        if (j > 1) {
          const string& prev2 = j - 2 == replace_idx ? replacement.text
                                                     : components[j - 2].text;
          context = prev2 + prev1;
        }
        const string& last_word =
            j == 0 ? string()
                   : (j - 1 == replace_idx ? replacement.text
                                           : components[j - 1].text);
        weight += EvaluateEdge(context, part, position == total_length,
                               grammar_.get(), last_word, converter_.get(),
                               s2t_cache_);
      } else {
        weight += orig_weights[j] - orig_weights[j - 1];
      }
      alternative->Extend(part, position, weight);
    }
    return alternative;
  };
  // The beam merges lines with equal two-word context; 他/她/它 or prefix
  // function words earlier in a sentence can therefore disappear even when
  // dictionary edges exist. Offer dictionary-backed native Sentence variants
  // beside top base results using real entries/codes and unchanged grammar
  // scores.
  vector<an<Sentence>> paired;
  paired.reserve(std::min(kMaxSentences, sentences.size() + 4));
  vector<an<Sentence>> deferred;
  vector<vector<an<Sentence>>> deferred_after(sentences.size());
  texts.clear();
  auto emit = [&](const an<Sentence>& candidate) {
    if (paired.size() >= kMaxSentences)
      return false;
    if (!texts.insert(candidate->text()).second)
      return false;
    paired.push_back(candidate);
    return true;
  };
  size_t paired_sources = 0;
  for (size_t s_idx = 0; s_idx < sentences.size(); ++s_idx) {
    const auto& sentence = sentences[s_idx];
    emit(sentence);
    for (const auto& ready : deferred_after[s_idx]) {
      emit(ready);
    }
    if (paired.size() == kMaxSentences)
      break;
    // Synthesize paired pronoun/prefix counterparts for leading base sentences
    // (s_idx < 4, capped at 3 sources) or retained compositional alternatives
    // (capped at 4 sources so up to 3 homophone endings can all be paired).
    const size_t max_paired_sources = sentence_compositional[s_idx] ? 4 : 3;
    if ((s_idx >= 4 && !sentence_compositional[s_idx]) ||
        paired_sources >= max_paired_sources)
      continue;
    bool added = false;
    const auto& components = sentence->components();
    // Preserve existing pronoun choices before using the slot for a missing
    // function-word prefix. A sentence can contain both kinds of ambiguity.
    for (int pass = 0; pass < 2 && !added; ++pass) {
      size_t start = 0;
      for (size_t i = 0; i < components.size() && !added; ++i) {
        size_t end = start + sentence->word_lengths()[i];
        const auto& original = components[i];
        if (pass == 0) {
          if (original.text.find("他") == string::npos &&
              original.text.find("她") == string::npos &&
              original.text.find("它") == string::npos) {
            start = end;
            continue;
          }
        } else {
          if (original.code.size() != 1 && i + 1 >= components.size()) {
            start = end;
            continue;
          }
          constexpr unsigned kPrefixRoles =
              kNegation | kAspect | kFrequency | kScope;
          if (!original.text.empty()) {
            auto last = original.text.end();
            utf8::prior(last, original.text.begin());
            if (FunctionWordRoles(std::string_view(
                    &*last, original.text.end() - last)) &
                kPrefixRoles) {
              start = end;
              continue;
            }
          }
        }
        auto vertex = graph.find(start);
        if (vertex != graph.end()) {
          auto edge = vertex->second.find(end);
          if (edge != vertex->second.end()) {
            if (pass == 0) {
              static const string kPronouns[3] = {"他", "她", "它"};
              for (const auto& from : kPronouns) {
                for (size_t pos = original.text.find(from);
                     pos != string::npos && !added;
                     pos = original.text.find(from, pos + from.size())) {
                  auto find_same_code = [&](const string& to) -> const DictEntry* {
                    if (to == from)
                      return &original;
                    auto variant = original.text;
                    variant.replace(pos, from.size(), to);
                    for (const auto& entry : edge->second) {
                      if (entry->code == original.code && entry->text == variant)
                        return entry.get();
                    }
                    return nullptr;
                  };
                  const DictEntry* he = find_same_code(kPronouns[0]);
                  const DictEntry* she = find_same_code(kPronouns[1]);
                  const DictEntry* it = find_same_code(kPronouns[2]);
                  // Require both 他 and 她 with the same code on this edge to
                  // treat it as a genuine 3rd-person pronoun slot (so lexical
                  // compounds like 其他/吉他 are never rewritten).
                  if (from == kPronouns[0] || from == kPronouns[1]) {
                    const DictEntry* human_other =
                        from == kPronouns[0] ? she : he;
                    if (!human_other)
                      continue;
                    emit(build_alternative(s_idx, i, *human_other));
                    if (it) {
                      auto it_alt = build_alternative(s_idx, i, *it);
                      if (s_idx < 2)
                        emit(it_alt);
                      else
                        deferred.push_back(it_alt);
                    }
                    added = true;
                  } else if (he && she) {
                    emit(build_alternative(s_idx, i, *he));
                    if (s_idx < 2)
                      emit(build_alternative(s_idx, i, *she));
                    else
                      deferred.push_back(build_alternative(s_idx, i, *she));
                    added = true;
                  }
                }
                if (added)
                  break;
              }
            } else {
              for (const auto& entry : edge->second) {
                if (entry->code != original.code || entry->text == original.text)
                  continue;
                if (!SwapsInPrefix(original, *entry))
                  continue;
                auto alternative = build_alternative(s_idx, i, *entry);
                // If the immediately following base sentence already offers
                // this prefix inside a compound (e.g. 未退+出 right after
                // 为+推出), defer the swapped alternative right after it so
                // the compound is not displaced while still recalling the swap.
                bool defer_next = false;
                if (s_idx + 1 < sentences.size()) {
                  const auto& next_sentence = sentences[s_idx + 1];
                  if (next_sentence->text() != alternative->text()) {
                    size_t at = 0;
                    const auto& parts = next_sentence->components();
                    for (size_t k = 0; k < parts.size(); ++k) {
                      if (at == start && parts[k].code.size() > entry->code.size() &&
                          parts[k].code.front() == entry->code.front() &&
                          parts[k].text.compare(0, entry->text.size(),
                                                entry->text) == 0) {
                        defer_next = true;
                        break;
                      }
                      at += next_sentence->word_lengths()[k];
                    }
                  }
                }
                if (defer_next)
                  deferred_after[s_idx + 1].push_back(alternative);
                else
                  emit(alternative);
                added = true;
                break;
              }
            }
          }
        }
        start = end;
      }
    }
    if (added)
      ++paired_sources;
    if (paired.size() == kMaxSentences)
      break;
  }
  for (const auto& candidate : deferred) {
    if (paired.size() == kMaxSentences)
      break;
    emit(candidate);
  }
  return paired;
}

an<Sentence> Poet::MakeSentence(const WordGraph& graph,
                                size_t total_length,
                                const string& preceding_text) {
  auto sentences = grammar_
                       ? MakeSentences(graph, total_length, preceding_text)
                       : MakeSentencesWithStrategy<DynamicProgramming>(
                             graph, total_length, preceding_text);
  return sentences.empty() ? nullptr : sentences.front();
}

vector<an<Sentence>> Poet::MakeSentences(const WordGraph& graph,
                                       size_t total_length,
                                       const string& preceding_text) {
  return MakeSentencesWithStrategy<BeamSearch>(graph, total_length,
                                               preceding_text);
}

}  // namespace rime
