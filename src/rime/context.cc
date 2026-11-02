//
// Copyright RIME Developers
// Distributed under the BSD License
//
// 2011-05-08 GONG Chen <chen.sst@gmail.com>
//
#include <algorithm>
#include <utility>
#include <utf8.h>
#include <rime/candidate.h>
#include <rime/context.h>
#include <rime/menu.h>
#include <rime/segmentation.h>

namespace rime {

const string kSelectedBeforeEditing = "selected_before_editing";

bool Context::Commit() {
  if (!IsComposing())
    return false;
  // notify the engine and interesting components
  commit_notifier_(this);
  // start over
  Clear();
  return true;
}

string Context::GetCommitText() const {
  if (get_option("dumb"))
    return string();
  return composition_.GetCommitText();
}

string Context::GetScriptText() const {
  return composition_.GetScriptText();
}

static const string kCaretSymbol("\xe2\x80\xb8");  // U+2038 ‸ CARET

string Context::GetSoftCursor() const {
  return get_option("soft_cursor") ? kCaretSymbol : string();
}

Preedit Context::GetPreedit() const {
  return composition_.GetPreedit(input_, caret_pos_, GetSoftCursor());
}

bool Context::IsComposing() const {
  return !input_.empty() || !composition_.empty();
}

bool Context::HasMenu() const {
  if (composition_.empty())
    return false;
  const auto& menu(composition_.back().menu);
  return menu && !menu->empty();
}

an<Candidate> Context::GetSelectedCandidate() const {
  if (composition_.empty())
    return nullptr;
  return composition_.back().GetSelectedCandidate();
}

bool Context::PushInput(char ch) {
  if (caret_pos_ >= input_.length()) {
    input_.push_back(ch);
    caret_pos_ = input_.length();
  } else {
    input_.insert(caret_pos_, 1, ch);
    ++caret_pos_;
  }
  update_notifier_(this);
  return true;
}

bool Context::PushInput(const string& str) {
  if (caret_pos_ >= input_.length()) {
    input_ += str;
    caret_pos_ = input_.length();
  } else {
    input_.insert(caret_pos_, str);
    caret_pos_ += str.length();
  }
  update_notifier_(this);
  return true;
}

bool Context::PopInput(size_t len) {
  if (caret_pos_ < len)
    return false;
  caret_pos_ -= len;
  input_.erase(caret_pos_, len);
  update_notifier_(this);
  return true;
}

bool Context::DeleteInput(size_t len) {
  if (caret_pos_ + len > input_.length())
    return false;
  input_.erase(caret_pos_, len);
  update_notifier_(this);
  return true;
}

void Context::Clear() {
  input_.clear();
  caret_pos_ = 0;
  composition_.clear();
  update_notifier_(this);
}

void Context::AbortComposition() {
  Clear();
  abort_notifier_(this);
}

bool Context::Select(size_t index) {
  if (composition_.empty())
    return false;
  Segment& seg(composition_.back());
  if (auto cand = seg.GetCandidateAt(index)) {
    seg.selected_index = index;
    seg.status = Segment::kSelected;
    DLOG(INFO) << "Selected: '" << cand->text() << "', index = " << index;
    select_notifier_(this);
    return true;
  }
  return false;
}

bool Context::Highlight(size_t index) {
  if (composition_.empty() || !composition_.back().menu)
    return false;
  Segment& seg(composition_.back());
  size_t candidate_count = seg.menu->Prepare(index + 1);
  size_t new_index =
      candidate_count > 0 ? (std::min)(candidate_count - 1, index) : 0;
  size_t previous_index = seg.selected_index;
  if (previous_index == new_index) {
    DLOG(INFO) << "selection has not changed, currently at " << new_index;
    return false;
  }
  seg.selected_index = new_index;
  update_notifier_(this);
  DLOG(INFO) << "selection changed from: " << previous_index
             << " to: " << new_index;
  return true;
}

bool Context::DeleteCandidate(size_t index) {
  if (composition_.empty())
    return false;
  Segment& seg(composition_.back());
  seg.selected_index = index;
  DLOG(INFO) << "Deleting candidate: " << seg.GetSelectedCandidate()->text();
  delete_notifier_(this);
  return true;  // CAVEAT: this doesn't mean anything is deleted for sure
}

bool Context::DeleteCurrentSelection() {
  if (composition_.empty())
    return false;
  Segment& seg(composition_.back());
  return DeleteCandidate(seg.selected_index);
}

bool Context::ConfirmCurrentSelection() {
  if (composition_.empty())
    return false;
  Segment& seg(composition_.back());
  seg.status = Segment::kSelected;
  if (auto cand = seg.GetSelectedCandidate()) {
    DLOG(INFO) << "Confirmed: '" << cand->text()
               << "', selected_index = " << seg.selected_index;
  } else {
    if (seg.end == seg.start) {
      // fluid_editor will confirm the whole sentence
      return false;
    }
    // confirm raw input
  }
  select_notifier_(this);
  return true;
}

void Context::BeginEditing() {
  for (auto it = composition_.rbegin(); it != composition_.rend(); ++it) {
    if (it->status > Segment::kSelected) {
      return;
    }
    if (it->status == Segment::kSelected) {
      it->tags.insert(kSelectedBeforeEditing);
      return;
    }
  }
}

bool Context::ConfirmPreviousSelection() {
  BeginEditing();
  return false;
}

bool Context::ReopenPreviousSegment() {
  if (composition_.Trim()) {
    if (!composition_.empty() &&
        composition_.back().status >= Segment::kSelected) {
      composition_.back().Reopen(caret_pos());
    }
    update_notifier_(this);
    return true;
  }
  return false;
}

bool Context::ClearPreviousSegment() {
  if (composition_.empty())
    return false;
  size_t where = composition_.back().start;
  if (where >= input_.length())
    return false;
  set_input(input_.substr(0, where));
  return true;
}

bool Context::ReopenPreviousSelection() {
  for (auto it = composition_.rbegin(); it != composition_.rend(); ++it) {
    if (it->status > Segment::kSelected)
      return false;
    if (it->status == Segment::kSelected) {
      // do not reopen the previous selection after editing input.
      if (it->tags.count(kSelectedBeforeEditing) != 0) {
        return false;
      }
      while (it != composition_.rbegin()) {
        composition_.pop_back();
      }
      it->Reopen(caret_pos());
      update_notifier_(this);
      return true;
    }
  }
  return false;
}

bool Context::ClearNonConfirmedComposition() {
  bool reverted = false;
  while (!composition_.empty() &&
         composition_.back().status < Segment::kSelected) {
    composition_.pop_back();
    reverted = true;
  }
  if (reverted) {
    composition_.Forward();
    DLOG(INFO) << "composition: " << composition_.GetDebugText();
  }
  return reverted;
}

bool Context::RefreshNonConfirmedComposition() {
  if (ClearNonConfirmedComposition()) {
    update_notifier_(this);
    return true;
  }
  return false;
}

void Context::set_caret_pos(size_t caret_pos) {
  if (caret_pos > input_.length())
    caret_pos_ = input_.length();
  else
    caret_pos_ = caret_pos;
  update_notifier_(this);
}

void Context::set_composition(Composition&& comp) {
  composition_ = std::move(comp);
}

void Context::set_input(const string& value) {
  input_ = value;
  caret_pos_ = input_.length();
  update_notifier_(this);
}

void Context::set_option(const string& name, bool value) {
  options_[name] = value;
  DLOG(INFO) << "Context::set_option " << name << " = " << value;
  option_update_notifier_(this, name);
}

bool Context::get_option(const string& name) const {
  auto it = options_.find(name);
  if (it != options_.end())
    return it->second;
  else
    return false;
}

void Context::set_property(const string& name, const string& value) {
  if (name == "quality_context_control") {
    const auto previous = GetPrecedingText();
    ControlPrecedingText(value);
    if (previous != GetPrecedingText() && IsComposing())
      RefreshNonConfirmedComposition();
    return;
  }
  if (name == "quality_context_protocol" || name == "quality_context_state" ||
      name == "quality_context_result" || name == "quality_context_commit" ||
      name == "quality_context_identity" || name.find("quality_context/") == 0)
    return;
  properties_[name] = value;
  property_update_notifier_(this, name);
}

string Context::get_property(const string& name) const {
  if (name == "quality_context_protocol")
    return "2";
  if (name == "quality_context_state") {
    auto state = properties_.find("quality_context/state");
    return state == properties_.end() ? "unbound" : state->second;
  }
  if (name == "quality_context_identity" || name == "quality_context_commit") {
    auto key = name == "quality_context_identity" ? "quality_context/identity"
                                                  : "quality_context/sequence";
    auto value = properties_.find(key);
    return value == properties_.end() ? "" : value->second;
  }
  // Internal text never becomes a property notification or C API snapshot.
  if (name.find("quality_context/") == 0)
    return string();
  auto it = properties_.find(name);
  if (it != properties_.end())
    return it->second;
  else
    return string();
}

static string context_tail(const string& text) {
  if (!utf8::is_valid(text.begin(), text.end()))
    return string();
  constexpr size_t kContextCharacters = 128;
  auto length = utf8::distance(text.begin(), text.end());
  auto start = text.begin();
  if (length > kContextCharacters)
    utf8::advance(start, length - kContextCharacters, text.end());
  return string(start, text.end());
}

string Context::GetPrecedingText(const string& composing_prefix) const {
  // Unmodified hosts retain the original latest-commit behavior. Once a host
  // opts in, even a rejected request must not reopen that unverified fallback.
  if (!properties_.count("quality_context/managed"))
    return composing_prefix.empty() ? commit_history_.latest_text()
                                    : composing_prefix;
  auto found = properties_.find("quality_context/tail");
  auto snapshot = properties_.find("quality_context/snapshot");
  bool fresh_without_history = snapshot != properties_.end() &&
                               snapshot->second == "empty_history";
  // Explicit legacy history.clear() must also stop stale contextual scoring.
  string tail = get_property("quality_context_state") != "available" ||
                        (commit_history_.empty() && !fresh_without_history) ||
                        found == properties_.end()
                    ? string() : found->second;
  return context_tail(tail + composing_prefix);
}

void Context::AppendPrecedingText(const string& text, bool history_was_empty) {
  if (!properties_.count("quality_context/managed"))
    return;
  if (history_was_empty &&
      properties_["quality_context/snapshot"] != "empty_history")
    properties_.erase("quality_context/tail");
  if (get_property("quality_context_state") == "invalid" || text.empty())
    return;
  properties_["quality_context/tail"] =
      context_tail(properties_["quality_context/tail"] + text);
  properties_.erase("quality_context/snapshot");
  auto& sequence = properties_["quality_context/sequence"];
  sequence = std::to_string(sequence.empty() ? 1 : std::stoull(sequence) + 1);
  properties_["quality_context/pending"] = sequence;
  if (get_property("quality_context_state") == "available")
    properties_["quality_context/state"] = "pending";
}

void Context::InvalidatePrecedingText() {
  properties_.erase("quality_context/tail");
  properties_.erase("quality_context/snapshot");
  properties_.erase("quality_context/pending");
  properties_.erase("quality_context/ack");
  properties_["quality_context/state"] = "invalid";
}

void Context::ControlPrecedingText(const string& request) {
  // Protocol 2 adds snapshot: the final field is a freshly read, bounded host
  // prefix, not evidence of persistent field identity. Never store/notify the
  // request. Native still owns the only retained text window.
  properties_["quality_context/managed"] = "1";
  properties_["quality_context_result"] = "invalid_request";
  vector<string> fields;
  size_t start = 0;
  do {
    auto end = request.find('\t', start);
    fields.push_back(request.substr(start, end - start));
    if (end == string::npos)
      break;
    start = end + 1;
    if (fields.size() == 3 && fields[0] == "snapshot") {
      fields.push_back(request.substr(start));
      break;
    }
  } while (fields.size() <= 4);
  if (fields.size() != 4) {
    InvalidatePrecedingText();
    return;
  }
  const auto& action = fields[0];
  const auto& domain = fields[1];
  const auto& epoch = fields[2];
  const auto& evidence = fields[3];
  auto token_char = [](unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_';
  };
  bool valid = !domain.empty() && domain.size() <= 128 &&
               std::all_of(domain.begin(), domain.end(), token_char) &&
               !epoch.empty() && epoch.size() <= 20 &&
               std::all_of(epoch.begin(), epoch.end(), [](unsigned char c) {
                 return c >= '0' && c <= '9';
               });
  if (!valid) {
    InvalidatePrecedingText();
    return;
  }
  bool same = properties_["quality_context/domain"] == domain &&
              properties_["quality_context/epoch"] == epoch;
  auto state = get_property("quality_context_state");
  if (action == "bind" &&
      (evidence == "verified" || evidence == "observed" || evidence == "unknown")) {
    if (same && state == "invalid") {
      properties_["quality_context_result"] = "invalid_epoch";
      return;
    }
    if (!same) {
      InvalidatePrecedingText();
      properties_["quality_context/state"] = "paused";
      properties_.erase("quality_context/pause");
    }
    if (properties_["quality_context/identity"] != evidence)
      properties_["quality_context/state"] = "paused";
    properties_["quality_context/domain"] = domain;
    properties_["quality_context/epoch"] = epoch;
    properties_["quality_context/identity"] = evidence;
  } else if (!same) {
    InvalidatePrecedingText();
    properties_["quality_context_result"] = "domain_mismatch";
    return;
  } else if (action == "snapshot") {
    if (state == "invalid" ||
        properties_["quality_context/identity"] == "unknown" ||
        !properties_["quality_context/pending"].empty() ||
        evidence.size() > 512 || evidence.find('\0') != string::npos ||
        !utf8::is_valid(evidence.begin(), evidence.end()) ||
        context_tail(evidence) != evidence) {
      InvalidatePrecedingText();
      return;
    }
    // Replace, never append: equal client IDs/carets can refer to another
    // field or a same-length edit. Only the current observed prefix is valid.
    properties_["quality_context/tail"] = evidence;
    properties_["quality_context/snapshot"] =
        commit_history_.empty() ? "empty_history" : "with_history";
    properties_["quality_context/state"] = "available";
    properties_.erase("quality_context/pause");
    properties_.erase("quality_context/ack");
  } else if (action == "break" &&
             (evidence == "edit" || evidence == "movement" ||
              evidence == "selection" || evidence == "raw_flush" ||
              evidence == "unknown" || evidence == "schema")) {
    InvalidatePrecedingText();
  } else if (action == "pause" &&
             (evidence == "blur" || evidence == "unverified" ||
              evidence == "ranges")) {
    if (state != "invalid")
      properties_["quality_context/state"] = "paused";
    properties_["quality_context/pause"] = evidence;
  } else if (action == "ready" || action == "ack") {
    auto identity = properties_["quality_context/identity"];
    if (state == "invalid" || identity == "unknown" || identity.empty()) {
      properties_["quality_context_result"] = "insufficient_evidence";
      return;
    }
    if (action == "ack") {
      if (evidence != properties_["quality_context/sequence"] ||
          evidence.empty() ||
          (evidence != properties_["quality_context/pending"] &&
           evidence != properties_["quality_context/ack"])) {
        InvalidatePrecedingText();
        properties_["quality_context_result"] = "stale_commit";
        return;
      }
      properties_.erase("quality_context/pending");
      properties_["quality_context/ack"] = evidence;
      if (state == "pending")
        properties_["quality_context/state"] = "available";
    } else {
      bool resume = evidence == "resume" && identity == "verified";
      bool run = evidence == "run" &&
                 properties_["quality_context/pause"].empty();
      if ((!resume && !run) || !properties_["quality_context/pending"].empty()) {
        properties_["quality_context_result"] = "insufficient_evidence";
        return;
      }
      properties_["quality_context/state"] = "available";
      properties_.erase("quality_context/pause");
    }
  } else {
    InvalidatePrecedingText();
    return;
  }
  properties_["quality_context_result"] = "ok";
}

void Context::ClearTransientOptions() {
  DLOG(INFO) << "Context::ClearTransientOptions";
  auto opt = options_.lower_bound("_");
  while (opt != options_.end() && !opt->first.empty() && opt->first[0] == '_') {
    DLOG(INFO) << "cleared opption: " << opt->first;
    options_.erase(opt++);
  }
  auto prop = properties_.lower_bound("_");
  while (prop != properties_.end() && !prop->first.empty() &&
         prop->first[0] == '_') {
    properties_.erase(prop++);
  }
}

}  // namespace rime
