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

  string last_word() const { return entry ? entry->text : string(); }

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
          if (FunctionWordRoles(string(suffix, current->text.end())) &
              kAfterPhrase) {
            ++count;
            break;
          }
        }
        // The dictionary can instead attach the relation to its object
        // (定位 + 到哪里). Recognize the same boundary in that segmentation.
        if (previous && previous->code.size() > 1 &&
            !FunctionWordRoles(previous->text)) {
          auto prefix = current->text.begin();
          utf8::next(prefix, current->text.end());
          if (FunctionWordRoles(string(current->text.begin(), prefix)) &
              kRelation)
            ++count;
        }
      }
      if (previous && current) {
        auto left = FunctionWordRoles(previous->text);
        auto right = FunctionWordRoles(current->text);
        // Require an adjacent dictionary phrase, not isolated common letters
        // or a chain made only of function words. A prefix such as 被 does not
        // establish that the following dictionary phrase is a verb: promoting
        // 被 + 好工作 would damage the valid 备好工作 alternative. Prefix roles
        // stay in the inventory but need lexical evidence before promotion.
        if ((right & kAfterPhrase) && !left && previous->code.size() > 1)
          ++count;
      }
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
static const opencc::SimpleConverter* TraditionalConverter() {
  static std::mutex mutex;
  static path loaded_user_dir;
  static path loaded_shared_dir;
  static bool initialized = false;
  static the<opencc::SimpleConverter> converter;
  const auto& deployer = Service::instance().deployer();
  std::lock_guard<std::mutex> lock(mutex);
  if (initialized && loaded_user_dir == deployer.user_data_dir &&
      loaded_shared_dir == deployer.shared_data_dir) {
    return converter.get();
  }
  initialized = true;
  loaded_user_dir = deployer.user_data_dir;
  loaded_shared_dir = deployer.shared_data_dir;
  converter.reset();
  for (auto dir : {loaded_user_dir, loaded_shared_dir}) {
    auto config = (dir / "opencc") / "s2t.json";
    if (std::filesystem::exists(config)) {
      try {
        converter = std::make_unique<opencc::SimpleConverter>(config.u8string());
        break;
      } catch (...) {
      }
    }
  }
  return converter.get();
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
  return cache.emplace(word, converter->Convert(word)).first->second;
}

static string CanonicalSentenceText(const Sentence& sentence,
                                    const opencc::SimpleConverter* converter,
                                    hash_map<string, string>& cache) {
  if (!converter)
    return sentence.text();
  string canon;
  canon.reserve(sentence.text().size());
  for (const auto& part : sentence.components())
    canon += CachedCanonicalWord(part.text, converter, cache);
  return canon;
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
                           const string& last_word) {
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
  const auto* converter = TraditionalConverter();
  if (!converter)
    return score;
  if (!aspect) {
    auto last = context.end();
    utf8::prior(last, context.begin());
    const string previous(last, context.end());
    // An empty context returns the grammar's "no collocation" value.
    const double unseen = grammar->Query(string(), word, false);
    for (const auto& form : {previous, converter->Convert(previous)}) {
      if (grammar->Query(form, word, false) > unseen)
        return score;
    }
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
      compare_(compare) {}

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
      hash_map<string, string>& canon_word_cache) {
    // Keep the top two distinct canonical readings, then preserve lexical
    // breadth across up to kMaxLineCandidates distinct canonical endings, and
    // retain runner-up prefixes for those endings (e.g. 别听瞎扯 beside
    // 别停瞎扯) without letting script variants or alternative segmentations
    // of the same text consume slots.
    vector<const Line*> ranked;
    ranked.reserve(final_state.size());
    for (const auto& item : final_state)
      ranked.push_back(&item.second);
    std::sort(ranked.begin(), ranked.end(),
              [&](const Line* a, const Line* b) { return compare(*b, *a); });
    vector<const Line*> result;
    result.reserve(kMaxFinalLines);
    set<string> raw_texts;
    set<string> canon_texts;
    hash_map<string, int> ending_counts;
    struct LineKey {
      bool ready = false;
      string raw;
      string canon;
      string end_key;
    };
    vector<LineKey> keys(ranked.size());
    auto key_of = [&](size_t idx) -> const LineKey& {
      auto& k = keys[idx];
      if (!k.ready) {
        const auto* line = ranked[idx];
        for (const auto* component : line->components()) {
          const string& word = component->last_word();
          k.raw += word;
          k.canon += CachedCanonicalWord(word, converter, canon_word_cache);
        }
        k.end_key =
            CachedCanonicalWord(line->last_word(), converter, canon_word_cache);
        k.ready = true;
      }
      return k;
    };
    auto accept = [&](size_t idx) {
      const auto& k = key_of(idx);
      result.push_back(ranked[idx]);
      raw_texts.insert(k.raw);
      canon_texts.insert(k.canon);
      ++ending_counts[k.end_key];
    };
    // Pass 1: strongest two distinct canonical readings.
    for (size_t idx = 0; idx < ranked.size() && result.size() < 2; ++idx) {
      const auto& k = key_of(idx);
      if (!raw_texts.count(k.raw) && !canon_texts.count(k.canon)) {
        accept(idx);
      }
    }
    // Pass 2: best reading for up to kMaxLineCandidates distinct endings.
    for (size_t idx = 0;
         idx < ranked.size() && ending_counts.size() < kMaxLineCandidates &&
         result.size() < kMaxFinalLines;
         ++idx) {
      const auto& k = key_of(idx);
      if (raw_texts.count(k.raw) || canon_texts.count(k.canon))
        continue;
      if (ending_counts.find(k.end_key) == ending_counts.end()) {
        accept(idx);
      }
    }
    // Pass 3: runner-up prefix for each already-selected ending.
    for (size_t idx = 0; idx < ranked.size() && result.size() < kMaxFinalLines;
         ++idx) {
      const auto& k = key_of(idx);
      if (raw_texts.count(k.raw) || canon_texts.count(k.canon))
        continue;
      auto it = ending_counts.find(k.end_key);
      if (it != ending_counts.end() && it->second < 2) {
        accept(idx);
      }
    }
    // Pass 4: additional distinct canonical prefixes for selected endings.
    for (size_t idx = 0; idx < ranked.size() && result.size() < kMaxFinalLines;
         ++idx) {
      const auto& k = key_of(idx);
      if (raw_texts.count(k.raw) || canon_texts.count(k.canon))
        continue;
      if (ending_counts.find(k.end_key) != ending_counts.end()) {
        accept(idx);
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
                                        hash_map<string, string>&) {
    return {&final_state};
  }
};

template <class Strategy>
vector<an<Sentence>> Poet::MakeSentencesWithStrategy(
    const WordGraph& graph,
    size_t total_length,
    const string& preceding_text) {
  const auto* converter = TraditionalConverter();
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
                                       candidate.last_word());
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
  set<string> texts;
  hash_map<string, string> canon_word_cache;
  auto lines =
      Strategy::FinalLines(found->second, compare_, converter, canon_word_cache);
  // Keep the model's first choice and its score unchanged. Within the retained
  // paths, offer a compositional alternative in the second slot rather than
  // filling the first slots with one lexical segmentation. This is candidate
  // diversity, not a frequency bonus for every function word.
  if (lines.size() > 2) {
    auto connections = lines.front()->functional_connections();
    auto alternative = std::find_if(lines.begin() + 1, lines.end(),
        [connections](const Line* line) {
          return line->functional_connections() > connections;
        });
    if (alternative != lines.end())
      std::rotate(lines.begin() + 1, alternative, alternative + 1);
  }
  for (const auto* line : lines) {
    auto sentence = New<Sentence>(language_);
    for (const auto* c : line->components()) {
      if (c->entry)
        sentence->Extend(*c->entry, c->end_pos, c->weight);
    }
    if (texts.insert(sentence->text()).second)
      sentences.push_back(sentence);
  }
  constexpr size_t kMaxSentences = BeamSearch::kMaxFinalLines;
  auto build_alternative = [&](const an<Sentence>& sentence, size_t replace_idx,
                               const DictEntry& replacement) {
    const auto& components = sentence->components();
    auto alternative = New<Sentence>(language_);
    vector<string> words;
    words.reserve(components.size());
    double weight = 0;
    size_t position = 0;
    for (size_t j = 0; j < components.size(); ++j) {
      const auto& part = j == replace_idx ? replacement : components[j];
      string context = words.empty() ? preceding_text : words.back();
      if (words.size() > 1)
        context = words[words.size() - 2] + context;
      position += sentence->word_lengths()[j];
      weight += EvaluateEdge(context, part, position == total_length,
                             grammar_.get(),
                             words.empty() ? string() : words.back());
      alternative->Extend(part, position, weight);
      words.push_back(part.text);
    }
    return alternative;
  };
  // The beam merges lines with equal two-word context; 他/她/它 or prefix
  // function words earlier in a sentence can therefore disappear even when
  // dictionary edges exist. Offer dictionary-backed native Sentence variants
  // beside each base result using real entries/codes and unchanged grammar
  // scores.
  vector<an<Sentence>> paired;
  vector<an<Sentence>> deferred;
  vector<vector<an<Sentence>>> deferred_after(sentences.size());
  texts.clear();
  set<string> canon_texts;
  auto emit = [&](const an<Sentence>& candidate) {
    if (paired.size() >= kMaxSentences)
      return false;
    string canon =
        CanonicalSentenceText(*candidate, converter, canon_word_cache);
    if (texts.count(candidate->text()) || canon_texts.count(canon))
      return false;
    texts.insert(candidate->text());
    canon_texts.insert(std::move(canon));
    paired.push_back(candidate);
    return true;
  };
  for (size_t s_idx = 0; s_idx < sentences.size(); ++s_idx) {
    const auto& sentence = sentences[s_idx];
    emit(sentence);
    for (const auto& ready : deferred_after[s_idx]) {
      emit(ready);
    }
    if (paired.size() == kMaxSentences)
      break;
    // Only synthesize paired pronoun/prefix counterparts for the primary beam
    // slots (up to kMaxLineCandidates), keeping runner-up lines lightweight.
    if (s_idx >= BeamSearch::kMaxLineCandidates)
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
        auto vertex = graph.find(start);
        if (vertex != graph.end()) {
          auto edge = vertex->second.find(end);
          if (edge != vertex->second.end()) {
            if (pass == 0) {
              for (const auto& from : {string("他"), string("她"), string("它")}) {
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
                  const DictEntry* he = find_same_code("他");
                  const DictEntry* she = find_same_code("她");
                  const DictEntry* it = find_same_code("它");
                  // Require both 他 and 她 with the same code on this edge to
                  // treat it as a genuine 3rd-person pronoun slot (so lexical
                  // compounds like 其他/吉他 are never rewritten).
                  if (from == "他" || from == "她") {
                    const DictEntry* human_other = from == "他" ? she : he;
                    if (!human_other)
                      continue;
                    emit(build_alternative(sentence, i, *human_other));
                    if (it) {
                      auto it_alt = build_alternative(sentence, i, *it);
                      if (s_idx < 2)
                        emit(it_alt);
                      else
                        deferred.push_back(it_alt);
                    }
                    added = true;
                  } else if (he && she) {
                    emit(build_alternative(sentence, i, *he));
                    if (s_idx < 2)
                      emit(build_alternative(sentence, i, *she));
                    else
                      deferred.push_back(build_alternative(sentence, i, *she));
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
                // Inside a longer phrase the prefix must precede another word.
                if (!SwapsInPrefix(original, *entry) ||
                    (original.code.size() != 1 && i + 1 >= components.size()))
                  continue;
                auto alternative = build_alternative(sentence, i, *entry);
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
