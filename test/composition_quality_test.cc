#include <gtest/gtest.h>
#include <rime/context.h>
#include <rime/deployer.h>
#include <rime/engine.h>
#include <rime/key_event.h>
#include <rime/menu.h>
#include <rime/service.h>
#include <rime/gear/grammar.h>
#include <rime/gear/poet.h>
#include <rime_api.h>

using namespace rime;

TEST(RimeCompositionQualityTest, CompleteAlternativesCanShareTheirFinalWord) {
  Poet poet(nullptr, nullptr);
  WordGraph graph;
  auto add = [&](int start, int end, const string& text, double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.push_back(start + 1);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  add(0, 2, "甲", -1);
  add(0, 2, "乙", -2);
  add(2, 4, "丙", -1);
  for (const auto& text : {"丁", "戊", "己", "庚", "辛", "壬", "癸"})
    add(2, 4, text, -100);
  auto sentences = poet.MakeSentences(graph, 4, "");
  ASSERT_EQ(14, sentences.size());
  EXPECT_EQ("甲丙", sentences[0]->text());
  EXPECT_EQ("乙丙", sentences[1]->text());
  EXPECT_GT(sentences[1]->weight(), sentences[2]->weight());
  // Runner-up prefix for non-top endings is also retained within the bound.
  bool found_runner_up = false;
  for (const auto& sentence : sentences) {
    if (sentence->text() == "乙丁") {
      found_runner_up = true;
      break;
    }
  }
  EXPECT_TRUE(found_runner_up);
}

TEST(RimeCompositionQualityTest, BoundedDistinctCompleteNativeSentences) {
  Poet poet(nullptr, nullptr);
  WordGraph graph;
  auto entry = [](const string& text, int code, double weight) {
    auto e = New<DictEntry>();
    e->text = text;
    e->code.push_back(code);
    e->weight = weight;
    return e;
  };
  graph[0][2].push_back(entry("起点", 3, -2));
  graph[2][4].push_back(entry("此处", 4, -1));
  graph[2][4].push_back(entry("彼处", 5, -3));
  graph[2][4].push_back(entry("此处", 6, -4));
  graph[2][4].push_back(entry("远处", 7, -6));
  auto sentences = poet.MakeSentences(graph, 4, "");
  ASSERT_EQ(3, sentences.size());
  EXPECT_EQ("起点此处", sentences[0]->text());
  EXPECT_EQ("起点彼处", sentences[1]->text());
  EXPECT_EQ("起点远处", sentences[2]->text());
  EXPECT_EQ(4, sentences[1]->end());
  EXPECT_EQ("sentence", sentences[1]->type());
  ASSERT_EQ(2, sentences[1]->code().size());
  EXPECT_EQ(5, sentences[1]->code()[1]);
  EXPECT_EQ(2, sentences[1]->components().size());
  // Both paths have the same length and unknown grammar context. The word
  // weight differs by two; the absolute penalty depends on loaded plugins.
  EXPECT_NEAR(2.0, sentences[0]->weight() - sentences[1]->weight(), 1e-10);
  EXPECT_EQ(sentences[0]->text(), poet.MakeSentence(graph, 4, "")->text());

  // Equal endings do not make the preceding alternatives interchangeable.
  graph.clear();
  graph[0][2].push_back(entry("需要", 1, -1));
  graph[2][4].push_back(entry("重新", 2, -1));
  graph[2][4].push_back(entry("认真", 3, -3));
  graph[4][6].push_back(entry("处理", 4, -1));
  sentences = poet.MakeSentences(graph, 6, "");
  ASSERT_EQ(2, sentences.size());
  EXPECT_EQ("需要重新处理", sentences[0]->text());
  EXPECT_EQ("需要认真处理", sentences[1]->text());
  EXPECT_EQ(6, sentences[1]->end());
  EXPECT_EQ(3, sentences[1]->code()[1]);

  // Export the retained alternatives before display filters merge script
  // variants, but never let sentence output grow with dictionary size.
  graph.clear();
  graph[0][2].push_back(entry("别", 1, -1));
  int code = 2;
  for (const auto& text : {"停下来", "停下來", "听下来", "听下來",
                           "听他说", "听她说", "听它说", "听传闻", "听謠言"}) {
    graph[2][8].push_back(entry(text, code, -double(code)));
    ++code;
  }
  sentences = poet.MakeSentences(graph, 8, "");
  ASSERT_EQ(7, sentences.size());
  EXPECT_EQ("别停下来", sentences[0]->text());
  EXPECT_EQ("别停下來", sentences[1]->text());
  EXPECT_EQ("别听下来", sentences[2]->text());
  for (const auto& sentence : sentences)
    EXPECT_EQ(8, sentence->end());
}

TEST(RimeCompositionQualityTest, PhraseSuffixAlternativeWithoutChangingModelWinner) {
  for (const auto& suffix : {"于", "到", "着", "的", "過"}) {
    SCOPED_TRACE(suffix);
    Poet poet(nullptr, nullptr);
    WordGraph graph;
    auto phrase = New<DictEntry>();
    phrase->text = "测试";
    phrase->code.assign({1, 2});
    phrase->weight = -1;
    graph[0][4].push_back(phrase);
    int syllable = 3;
    for (const auto& text : {"甲", "乙", suffix}) {
      auto ending = New<DictEntry>();
      ending->text = text;
      ending->code.push_back(syllable);
      ending->weight = -syllable++;
      graph[4][6].push_back(ending);
    }
    auto sentences = poet.MakeSentences(graph, 6, "");
    ASSERT_EQ(3, sentences.size());
    EXPECT_EQ("测试甲", sentences[0]->text());
    EXPECT_EQ(string("测试") + suffix, sentences[1]->text());
    EXPECT_LT(sentences[1]->weight(), sentences[0]->weight());
    EXPECT_EQ(5, sentences[1]->code().back());
    // A lone character is not enough evidence for a phrase/marker structure.
    phrase->code.resize(1);
    auto isolated = poet.MakeSentences(graph, 6, "");
    ASSERT_EQ(3, isolated.size());
    EXPECT_EQ("测试乙", isolated[1]->text());
  }
  // A dictionary phrase after 被 is not necessarily a verb phrase. Keep a
  // lower-scored 被 + 好工作 from displacing an ordinary model alternative.
  Poet poet(nullptr, nullptr);
  WordGraph graph;
  auto add = [&](int start, int end, const string& text, int syllables, double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.assign(syllables, 1);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  add(0, 4, "备好", 2, -1);
  add(4, 8, "工作", 2, -1);
  add(4, 8, "工具", 2, -2);
  add(0, 2, "被", 1, -3);
  add(2, 8, "好工作", 3, -4);
  auto ordinary = poet.MakeSentences(graph, 8, "");
  ASSERT_EQ(3, ordinary.size());
  EXPECT_EQ("备好工作", ordinary[0]->text());
  EXPECT_EQ("备好工具", ordinary[1]->text());
}

TEST(RimeCompositionQualityTest, GenderPairUsesRealDictionaryEdgesAfterBeamMerge) {
  Poet poet(nullptr, nullptr);
  WordGraph graph;
  auto add = [&](int start, int end, const string& text,
                 std::initializer_list<int> code, double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.assign(code);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  add(0, 4, "我和", {1, 2}, -1);
  add(4, 6, "她", {3}, -1);
  add(4, 6, "他", {3}, -3);
  add(4, 6, "它", {3}, -9);
  add(6, 10, "说了", {4, 5}, -1);
  auto sentences = poet.MakeSentences(graph, 10, "");
  ASSERT_EQ(3, sentences.size());
  EXPECT_EQ("我和她说了", sentences[0]->text());
  EXPECT_EQ("我和他说了", sentences[1]->text());
  EXPECT_EQ(sentences[0]->code(), sentences[1]->code());
  EXPECT_EQ(3, sentences[1]->components().size());
  EXPECT_EQ("他", sentences[1]->components()[1].text);
  EXPECT_NEAR(2.0, sentences[0]->weight() - sentences[1]->weight(), 1e-10);
  // A different reading may survive as a normal model candidate, but must not
  // be rewritten to the first sentence's code by the pairing operation.
  graph[4][6][1]->code[0] = 99;
  sentences = poet.MakeSentences(graph, 10, "");
  ASSERT_EQ(3, sentences.size());
  EXPECT_EQ("我和他说了", sentences[1]->text());
  EXPECT_EQ(99, sentences[1]->components()[1].code[0]);
  // With that edge absent, never synthesize 他. 它 may still appear through
  // the ordinary grammar-ranked path, rather than forced gender pairing.
  graph[4][6].erase(graph[4][6].begin() + 1);
  sentences = poet.MakeSentences(graph, 10, "");
  ASSERT_EQ(2, sentences.size());
  EXPECT_EQ("我和她说了", sentences[0]->text());
  EXPECT_EQ("我和它说了", sentences[1]->text());
}

TEST(RimeCompositionQualityTest, HomophonePrefixKeepsNativeCodesAndExistingChoices) {
  Poet poet(nullptr, nullptr);
  WordGraph graph;
  auto add = [&](int start, int end, const string& text,
                 std::initializer_list<int> code, double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.assign(code);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  add(0, 2, "为", {1}, -1);
  add(0, 2, "未", {1}, -4);
  add(2, 6, "保存", {2, 3}, -1);
  add(6, 8, "这份", {4, 5}, -1);
  add(8, 12, "文件", {6, 7}, -1);
  auto sentences = poet.MakeSentences(graph, 12, "");
  ASSERT_GE(sentences.size(), 2);
  EXPECT_EQ("为保存这份文件", sentences[0]->text());
  EXPECT_EQ("未保存这份文件", sentences[1]->text());
  EXPECT_EQ(sentences[0]->code(), sentences[1]->code());
  EXPECT_EQ("未", sentences[1]->components()[0].text);
  EXPECT_NEAR(3.0, sentences[0]->weight() - sentences[1]->weight(), 1e-10);
  // A prefix already available inside a compound must not generate another
  // sentence ahead of it: 未退 + 出 should not be displaced by 未 + 推出.
  graph.clear();
  add(0, 2, "为", {1}, -1);
  add(0, 2, "未", {1}, -9);
  add(2, 6, "推出", {2, 3}, -1);
  add(0, 4, "未退", {1, 2}, -2);
  add(4, 6, "出", {3}, -1);
  sentences = poet.MakeSentences(graph, 6, "");
  ASSERT_GE(sentences.size(), 2);
  EXPECT_EQ("为推出", sentences[0]->text());
  EXPECT_EQ("未退出", sentences[1]->text());
  // New function-word alternatives must not take the existing 他/她 slot.
  graph.clear();
  add(0, 2, "为", {1}, -1);
  add(0, 2, "未", {1}, -4);
  add(2, 4, "他", {2}, -1);
  add(2, 4, "她", {2}, -3);
  add(4, 8, "保存", {3, 4}, -1);
  add(8, 12, "文件", {5, 6}, -1);
  sentences = poet.MakeSentences(graph, 12, "");
  ASSERT_GE(sentences.size(), 2);
  EXPECT_EQ("为他保存文件", sentences[0]->text());
  EXPECT_EQ("为她保存文件", sentences[1]->text());
  // The prefix can sit inside a stored phrase. 请再 and 请在 share a code;
  // after two more words the beam merges both histories, so 请再 must come
  // back as the paired reading. Unrelated single-character changes do not.
  graph.clear();
  add(0, 4, "请在", {1, 2}, -1);
  add(0, 4, "请再", {1, 2}, -4);
  add(0, 4, "清在", {1, 2}, -5);
  add(4, 8, "保存", {3, 4}, -1);
  add(8, 12, "一次", {5, 6}, -1);
  sentences = poet.MakeSentences(graph, 12, "");
  ASSERT_GE(sentences.size(), 2);
  EXPECT_EQ("请在保存一次", sentences[0]->text());
  EXPECT_EQ("请再保存一次", sentences[1]->text());
  EXPECT_EQ(sentences[0]->code(), sentences[1]->code());
  for (const auto& sentence : sentences)
    EXPECT_NE("清在保存一次", sentence->text());
  // A prefix at the start of a stored phrase does not modify the next word.
  graph.clear();
  add(0, 4, "夜晚", {1, 2}, -1);
  add(0, 4, "也晚", {1, 2}, -4);
  add(4, 6, "的", {3}, -1);
  add(6, 10, "灯光", {4, 5}, -1);
  sentences = poet.MakeSentences(graph, 10, "");
  ASSERT_FALSE(sentences.empty());
  EXPECT_EQ("夜晚的灯光", sentences[0]->text());
  for (const auto& sentence : sentences)
    EXPECT_NE("也晚的灯光", sentence->text());
}

TEST(RimeCompositionQualityTest, PronounRecallIncludesItWithoutRewritingLexicalCompounds) {
  Poet poet(nullptr, nullptr);
  WordGraph graph;
  auto add = [&](int start, int end, const string& text,
                 std::initializer_list<int> code, double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.assign(code);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  // Genuine pronoun slot: 把他/把她/把它 all share the same code on [0,4].
  // Even with many competing verb homophones, 把它打开 must not be dropped,
  // and model winner #1 (把他打开) plus #2 (把她打开) stay intact.
  add(0, 4, "把他", {1, 2}, -1);
  add(0, 4, "把她", {1, 2}, -3);
  add(0, 4, "把它", {1, 2}, -5);
  add(4, 8, "打开", {3, 4}, -1);
  int c = 5;
  for (const auto& verb : {"大开", "答开", "大楷", "打凯", "达开", "搭开"}) {
    add(4, 8, verb, {3, c}, -double(c));
    ++c;
  }
  auto sentences = poet.MakeSentences(graph, 8, "");
  ASSERT_GE(sentences.size(), 3);
  EXPECT_EQ("把他打开", sentences[0]->text());
  EXPECT_EQ("把她打开", sentences[1]->text());
  EXPECT_EQ("把它打开", sentences[2]->text());
  EXPECT_EQ(sentences[0]->code(), sentences[2]->code());

  // Lexical compound without a 他/她 gender pair (其他/其它 without 其她) must
  // not be treated as a pronoun slot.
  graph.clear();
  add(0, 4, "其他", {1, 2}, -1);
  add(0, 4, "其它", {1, 2}, -5);
  add(4, 6, "的", {3}, -1);
  add(6, 8, "人", {4}, -1);
  add(6, 8, "事", {5}, -2);
  sentences = poet.MakeSentences(graph, 8, "");
  ASSERT_FALSE(sentences.empty());
  EXPECT_EQ("其他的人", sentences[0]->text());
  for (const auto& sentence : sentences) {
    EXPECT_NE("其它的人", sentence->text());
  }
}

TEST(RimeCompositionQualityTest, PrefixSwapNotSuppressedByUnrelatedOrLowerScoredPrefix) {
  Poet poet(nullptr, nullptr);
  WordGraph graph;
  auto add = [&](int start, int end, const string& text,
                 std::initializer_list<int> code, double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.assign(code);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  // An earlier sentence starting with 未 (未处理+玩+的问题) must not suppress
  // swapping 爲->未 on a later sentence (爲+处理完+的问题 -> 未+处理完+的问题).
  add(0, 6, "未处理", {1, 2, 3}, -1);
  add(6, 8, "玩", {4}, -1);
  add(6, 8, "晚", {4}, -2.5);
  add(8, 14, "的问题", {5, 6, 7}, -1);
  add(0, 2, "爲", {1}, -1);
  add(0, 2, "未", {1}, -4);
  add(2, 8, "处理完", {2, 3, 4}, -1.5);
  auto sentences = poet.MakeSentences(graph, 14, "");
  ASSERT_GE(sentences.size(), 3);
  EXPECT_EQ("未处理玩的问题", sentences[0]->text());
  bool found = false;
  for (const auto& sentence : sentences) {
    if (sentence->text() == "未处理完的问题") {
      found = true;
      break;
    }
  }
  EXPECT_TRUE(found);

  // A lower-scoring unrelated sentence starting with 未 (未补数) must not
  // suppress swapping 爲->未 on the winner (爲部署 -> 未部署).
  graph.clear();
  add(0, 2, "爲", {1}, -1);
  add(0, 2, "未", {1}, -3);
  add(2, 6, "部署", {2, 3}, -1);
  add(2, 6, "不熟", {2, 3}, -2);
  add(0, 4, "未补", {1, 2}, -5);
  add(4, 6, "数", {3}, -5);
  sentences = poet.MakeSentences(graph, 6, "");
  ASSERT_GE(sentences.size(), 2);
  EXPECT_EQ("爲部署", sentences[0]->text());
  EXPECT_EQ("未部署", sentences[1]->text());
}

TEST(RimeCompositionQualityTest, RunnerUpPrefixRecalledForNonTopEndings) {
  Poet poet(nullptr, nullptr);
  WordGraph graph;
  auto add = [&](int start, int end, const string& text,
                 std::initializer_list<int> code, double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.assign(code);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  add(0, 4, "别停", {1, 2}, -1);
  add(0, 4, "别听", {1, 2}, -3);
  add(4, 8, "下车", {3, 4}, -1);
  add(4, 8, "瞎扯", {3, 4}, -2);
  add(4, 8, "下撤", {3, 4}, -4);
  auto sentences = poet.MakeSentences(graph, 8, "");
  ASSERT_GE(sentences.size(), 4);
  EXPECT_EQ("别停下车", sentences[0]->text());
  bool found = false;
  for (const auto& sentence : sentences) {
    if (sentence->text() == "别听瞎扯") {
      found = true;
      break;
    }
  }
  EXPECT_TRUE(found);
}

TEST(RimeCompositionQualityTest, LegacyHostKeepsExistingContextUntilOptIn) {
  the<Engine> engine(Engine::Create());
  auto ctx = engine->context();
  engine->CommitText("我");
  EXPECT_EQ("我", ctx->GetPrecedingText());
  engine->CommitText("很");
  EXPECT_EQ("很", ctx->GetPrecedingText());
  EXPECT_EQ("正在", ctx->GetPrecedingText("正在"));
  EXPECT_TRUE(ctx->get_property("quality_context_commit").empty());
  // A host opting into the protocol cannot fall back to unverified history.
  ctx->set_property("quality_context_control", "bind\tfield\t1\tunknown");
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
  ctx->set_property("quality_context_control", "malformed");
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
}

TEST(RimeCompositionQualityTest, ContextBoundariesAndLegacyHistory) {
  the<Engine> engine(Engine::Create());
  auto ctx = engine->context();
  auto control = [ctx](const string& request) {
    ctx->set_property("quality_context_control", request);
    return ctx->get_property("quality_context_result");
  };
  EXPECT_EQ("2", ctx->get_property("quality_context_protocol"));
  ASSERT_EQ("ok", control("bind\tfield-A\t1\tobserved"));
  ASSERT_EQ("ok", control("ready\tfield-A\t1\trun"));
  engine->CommitText("我");
  EXPECT_TRUE(ctx->GetPrecedingText().empty());  // not yet host-confirmed
  EXPECT_EQ("1", ctx->get_property("quality_context_commit"));
  ASSERT_EQ("ok", control("ack\tfield-A\t1\t1"));
  engine->CommitText("正在");
  ASSERT_EQ("ok", control("ack\tfield-A\t1\t2"));
  EXPECT_EQ("我正在", ctx->GetPrecedingText());
  EXPECT_EQ("正在", ctx->commit_history().latest_text());
  ctx->Clear();
  ASSERT_EQ("ok", control("bind\tfield-A\t1\tobserved"));
  EXPECT_EQ("我正在处理", ctx->GetPrecedingText("处理"));
  ASSERT_EQ("ok", control("ack\tfield-A\t1\t2"));  // no duplicate append
  EXPECT_EQ("我正在", ctx->GetPrecedingText());
  ASSERT_EQ("ok", control("pause\tfield-A\t1\tblur"));
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
  EXPECT_EQ("insufficient_evidence", control("ready\tfield-A\t1\tresume"));
  EXPECT_EQ("insufficient_evidence", control("ready\tfield-A\t1\trun"));
  ASSERT_EQ("ok", control("bind\tfield-A\t1\tverified"));
  ASSERT_EQ("ok", control("ready\tfield-A\t1\tresume"));
  EXPECT_EQ("我正在", ctx->GetPrecedingText());  // retained, not blur-cleared
  ASSERT_EQ("ok", control("bind\tfield-B\t1\tobserved"));
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
  ASSERT_EQ("ok", control("ready\tfield-B\t1\trun"));
  engine->CommitText("你");
  ASSERT_EQ("ok", control("ack\tfield-B\t1\t3"));
  ASSERT_EQ("ok", control("bind\tfield-A\t1\tobserved"));
  EXPECT_TRUE(ctx->GetPrecedingText().empty());  // no per-domain text stash
  ASSERT_EQ("ok", control("ready\tfield-A\t1\trun"));
  engine->CommitText("很");
  ASSERT_EQ("ok", control("ack\tfield-A\t1\t4"));
  ASSERT_EQ("ok", control("bind\tfield-A\t2\tobserved"));
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
  ASSERT_EQ("ok", control("ready\tfield-A\t2\trun"));
  engine->CommitText("过");
  ASSERT_EQ("ok", control("ack\tfield-A\t2\t5"));
  engine->ProcessKey(KeyEvent(XK_BackSpace, 0));
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
  EXPECT_EQ("invalid_epoch", control("bind\tfield-A\t2\tobserved"));
  ASSERT_EQ("ok", control("bind\tfield-A\t3\tobserved"));
  ASSERT_EQ("ok", control("ready\tfield-A\t3\trun"));
  engine->CommitText("新");
  ASSERT_EQ("ok", control("ack\tfield-A\t3\t6"));
  EXPECT_EQ("新", ctx->GetPrecedingText());
  ctx->commit_history().clear();
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
  engine->CommitText("独立");
  ASSERT_EQ("ok", control("ack\tfield-A\t3\t7"));
  EXPECT_EQ("独立", ctx->GetPrecedingText());
  ASSERT_EQ("ok", control("break\tfield-A\t3\traw_flush"));
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
  the<Engine> other(Engine::Create());
  EXPECT_TRUE(other->context()->GetPrecedingText().empty());
}

TEST(RimeCompositionQualityTest, FreshHostPrefixReplacesRatherThanResumesOldField) {
  the<Engine> engine(Engine::Create());
  auto ctx = engine->context();
  auto control = [ctx](const string& request) {
    ctx->set_property("quality_context_control", request);
    return ctx->get_property("quality_context_result");
  };
  ASSERT_EQ("ok", control("bind\tclient\t1\tobserved"));
  ASSERT_EQ("ok", control("snapshot\tclient\t1\t我正在"));
  EXPECT_EQ("我正在", ctx->GetPrecedingText());
  EXPECT_TRUE(ctx->commit_history().empty());  // not learned/committed input
  EXPECT_TRUE(ctx->get_property("quality_context_control").empty());
  EXPECT_TRUE(ctx->get_property("quality_context/tail").empty());
  engine->CommitText("处理");
  ASSERT_EQ("ok", control("ack\tclient\t1\t1"));
  EXPECT_EQ("我正在处理", ctx->GetPrecedingText());
  ASSERT_EQ("ok", control("pause\tclient\t1\tblur"));
  ASSERT_EQ("ok", control("snapshot\tclient\t1\t你已经完成"));
  EXPECT_EQ("你已经完成", ctx->GetPrecedingText());
  EXPECT_EQ("处理", ctx->commit_history().latest_text());
  ctx->commit_history().clear();
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
  ASSERT_EQ("ok", control("snapshot\tclient\t1\t我\t你🦊"));
  EXPECT_EQ("我\t你🦊", ctx->GetPrecedingText());
  ASSERT_EQ("ok", control("snapshot\tclient\t1\t"));
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
  EXPECT_EQ("invalid_request", control("snapshot\tclient\t1\t" + string(129, 'a')));
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
  ASSERT_EQ("ok", control("bind\tclient\t2\tobserved"));
  EXPECT_EQ("invalid_request", control("snapshot\tclient\t2\t" + string("\xff")));
  ASSERT_EQ("ok", control("bind\tclient\t3\tobserved"));
  EXPECT_EQ("domain_mismatch", control("snapshot\tother\t3\t不应使用"));
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
}

TEST(RimeCompositionQualityTest, ChangedPrefixRefreshesOnlyUnconfirmedChoices) {
  Context ctx;
  ctx.set_property("quality_context_control", "bind\tfield\t1\tobserved");
  ctx.set_property("quality_context_control", "snapshot\tfield\t1\t我");
  ctx.set_input("abc");
  auto offer = [&](Segment::Status status) {
    ctx.composition().clear();
    Segment segment(0, 3);
    segment.status = status;
    segment.menu = New<Menu>();
    segment.menu->AddTranslation(New<UniqueTranslation>(
        New<SimpleCandidate>("phrase", 0, 3, "旧候选")));
    ctx.composition().push_back(segment);
  };
  offer(Segment::kGuess);
  ASSERT_TRUE(ctx.GetSelectedCandidate());
  ctx.set_property("quality_context_control", "snapshot\tfield\t1\t我");
  ASSERT_TRUE(ctx.GetSelectedCandidate());  // unchanged input keeps highlight
  ctx.set_property("quality_context_control", "snapshot\tfield\t1\t你");
  EXPECT_FALSE(ctx.GetSelectedCandidate());  // producer must regenerate choices
  EXPECT_EQ("abc", ctx.input());
  offer(Segment::kSelected);
  ctx.set_property("quality_context_control", "snapshot\tfield\t1\t他");
  ASSERT_TRUE(ctx.GetSelectedCandidate());
  EXPECT_EQ("旧候选", ctx.GetSelectedCandidate()->text());
  offer(Segment::kGuess);
  ctx.set_property("quality_context_control", "break\tfield\t1\tunknown");
  EXPECT_FALSE(ctx.GetSelectedCandidate());
  EXPECT_EQ("abc", ctx.input());
}

TEST(RimeCompositionQualityTest, UnicodeLimitAndFailClosedControl) {
  the<Engine> engine(Engine::Create());
  auto ctx = engine->context();
  ctx->set_property("quality_context_control", "bind\tfield\t1\tverified");
  ctx->set_property("quality_context_control", "ready\tfield\t1\trun");
  string middle;
  for (int i = 0; i < 127; ++i)
    middle += "乙";
  engine->CommitText("甲");
  engine->CommitText(middle);
  engine->CommitText("🦊");
  ctx->set_property("quality_context_control", "ack\tfield\t1\t3");
  EXPECT_EQ(middle + "🦊", ctx->GetPrecedingText());
  EXPECT_EQ("🦊", ctx->commit_history().latest_text());
  ctx->set_property("quality_context_control", "bind\tfield\t1\tverified\textra");
  EXPECT_EQ("invalid_request", ctx->get_property("quality_context_result"));
  EXPECT_EQ("invalid", ctx->get_property("quality_context_state"));
  engine->CommitText("不应继续");
  EXPECT_TRUE(ctx->GetPrecedingText().empty());
  ctx->set_property("quality_context_control", "bind\tfield\t2\tverified");
  ctx->set_property("quality_context_control", "ready\tfield\t2\trun");
  engine->CommitText("重新");
  ctx->set_property("quality_context_control", "ack\tfield\t2\t4");
  EXPECT_EQ("重新", ctx->GetPrecedingText());
  EXPECT_TRUE(ctx->get_property("quality_context/tail").empty());
  ctx->set_property("quality_context/tail", "不能改写");
  EXPECT_EQ("重新", ctx->GetPrecedingText());
}

TEST(RimeCompositionQualityTest, SentenceEndingBonusNeedsPlausibleBoundary) {
  // A deterministic model isolates sentence ranking from corpus updates. The
  // real OpenCC converter must read the tiny fixture and convert 块 to 塊.
  struct EndingGrammar : Grammar {
    double Query(const string& context, const string& word, bool rear) override {
      if (context.empty()) return -12;
      // Observed model values: a shared 了$ bonus hides this distinction.
      if (word == "$" && (context == "消亡了" || context == "逐渐消亡了" ||
                          context == "渐渐消亡了" || context == "逐步消亡了"))
        return -3.0931;
      if (word == "$" && (context == "小王了" || context == "结束了" ||
                          context == "逐渐小王了" || context == "渐渐小王了" ||
                          context == "逐步小王了"))
        return -4.9594;
      if (word == "$") return -10;
      if ((context == "有" && word == "鳥") ||
          (context == "塊" && word == "糖") ||
          (context == "块" && word == "汤")) return -1;
      if (!rear && context == "消亡" && word == "了") return -3.3162;
      if (!rear) return -12;
      if (word == "服") return -3;
      if (word == "修复" || word == "幼鸟" || word == "结束") return -5;
      if (word == "糖" || word == "鳥" || word == "了") return -2;
      if (word == "汤") return -4;
      return -12;
    }
  };
  struct EndingComponent : Grammar::Component {
    Grammar* Create(Config*) override { return new EndingGrammar; }
  };
  auto& deployer = Service::instance().deployer();
  struct Restore {
    Deployer& deployer;
    path user, shared;
    RimeModule* module;
    ~Restore() {
      deployer.user_data_dir = user;
      deployer.shared_data_dir = shared;
      Registry::instance().Unregister("grammar");
      if (module) module->initialize();
    }
  } restore{deployer, deployer.user_data_dir, deployer.shared_data_dir,
            rime_get_api()->find_module("grammar")};
  deployer.user_data_dir = deployer.shared_data_dir = path("poet");
  Registry::instance().Register("grammar", new EndingComponent);
  Poet poet(nullptr, nullptr);
  auto winner = [&](const string& left, const string& right,
                    const string& other_left, const string& other_right) {
    WordGraph graph;
    auto add = [&](int start, int end, const string& word, double weight) {
      auto entry = New<DictEntry>();
      entry->text = word;
      entry->weight = weight;
      entry->code.push_back(start + 1);
      graph[start][end].push_back(entry);
    };
    add(0, 2, left, -1);
    add(2, 6, right, -1);
    add(0, 4, other_left, -2);
    add(4, 6, other_right, -1);
    return poet.MakeSentence(graph, 6, "")->text();
  };
  // Without the correction, the unrelated sentence-final 服 bonus wins.
  EXPECT_EQ("未修复", winner("维修", "服", "未", "修复"));
  // Both original-script and converted boundary evidence preserve real words.
  EXPECT_EQ("窗外有鳥", winner("窗外有", "鳥", "窗外", "幼鸟"));
  EXPECT_EQ("一块糖", winner("一块", "糖", "一块", "汤"));
  // A valid aspect construction stays available under its contextual score.
  EXPECT_EQ("结束了", winner("结束", "了", "事情", "结束"));
  EXPECT_EQ("消亡了", winner("小王", "了", "消亡", "了"));
  // Truncating a longer context to 小王了 must not override 轮到小王.
  EXPECT_EQ("轮到小王了", winner("轮到小王", "了", "轮到消亡", "了"));
  // Exercise real prefix/word/particle edges rather than a single compound.
  for (const auto& prefix : {"逐渐", "渐渐", "逐步", "通知", "已经"}) {
    SCOPED_TRACE(prefix);
    WordGraph graph;
    auto add = [&](int start, int end, const string& text, double weight) {
      auto entry = New<DictEntry>();
      entry->text = text;
      entry->code.push_back(start + 1);
      entry->weight = weight;
      graph[start][end].push_back(entry);
    };
    add(0, 4, prefix, -1);
    add(4, 8, "小王", -1);
    add(4, 8, "消亡", -2);
    add(8, 10, "了", -1);
    const bool gradual = string(prefix) != "通知" && string(prefix) != "已经";
    EXPECT_EQ(string(prefix) + (gradual ? "消亡了" : "小王了"),
              poet.MakeSentence(graph, 10, "")->text());
  }
}

TEST(RimeCompositionQualityTest, ScriptVariantsDeferredWithoutDroppingDistinctGlyphs) {
  // Uses the tiny poet/opencc/s2t.json fixture (块 -> 塊). Script-equivalent
  // forms must not crowd out distinct readings in slots 1..2, yet the distinct
  // raw glyph (一塊糖) must remain available when Traditional display is active.
  auto& deployer = Service::instance().deployer();
  struct Restore {
    Deployer& deployer;
    path user, shared;
    ~Restore() {
      deployer.user_data_dir = user;
      deployer.shared_data_dir = shared;
    }
  } restore{deployer, deployer.user_data_dir, deployer.shared_data_dir};
  deployer.user_data_dir = deployer.shared_data_dir = path("poet");
  Poet poet(nullptr, nullptr);
  WordGraph graph;
  auto add = [&](int start, int end, const string& text, int code,
                 double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.push_back(code);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  add(0, 4, "一块", 1, -1);
  add(0, 4, "一塊", 1, -1.5);
  add(0, 4, "伊快", 1, -3);
  add(4, 6, "糖", 2, -1);
  add(4, 6, "汤", 2, -2);
  auto sentences = poet.MakeSentences(graph, 6, "");
  ASSERT_GE(sentences.size(), 3);
  EXPECT_EQ("一块糖", sentences[0]->text());
  // Distinct canonical reading takes slot 2 ahead of the script variant.
  EXPECT_EQ("一块汤", sentences[1]->text());
  bool found_trad_glyph = false;
  for (const auto& sentence : sentences) {
    if (sentence->text() == "一塊糖") {
      found_trad_glyph = true;
      break;
    }
  }
  EXPECT_TRUE(found_trad_glyph);
}

TEST(RimeCompositionQualityTest, CanonicalWordCacheClearBoundaryStaysMemorySafe) {
  // Drive Poet's 4096-entry s2t_cache_ directly across its clear() boundary
  // mid-FinalLines (both Pass 2 and Pass 3) using heap-allocated (>24 byte)
  // strings so ASan deterministically catches any dangling reference.
  auto& deployer = Service::instance().deployer();
  struct Restore {
    Deployer& deployer;
    path user, shared;
    ~Restore() {
      deployer.user_data_dir = user;
      deployer.shared_data_dir = shared;
    }
  } restore{deployer, deployer.user_data_dir, deployer.shared_data_dir};
  deployer.user_data_dir = deployer.shared_data_dir = path("poet");
  Poet poet(nullptr, nullptr);
  auto add = [](WordGraph& graph, int start, int end, const string& text,
                int code, double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.push_back(code);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  // Each batch inserts ~7 distinct prefixes and ~7 distinct suffixes (~14 new
  // cache entries per call). Run 320 calls (>4400 entries) so clear() triggers
  // right inside FinalLines Pass 2 and Pass 3 across multiple batches.
  for (int batch = 0; batch < 320; ++batch) {
    WordGraph graph;
    for (int p = 0; p < 3; ++p) {
      add(graph, 0, 2,
          "long_heap_prefix_token_padding_" + std::to_string(batch) + "_" +
              std::to_string(p),
          1, -1.0 - p);
    }
    for (int e = 0; e < 7; ++e) {
      add(graph, 2, 4,
          "long_heap_ending_token_padding_" + std::to_string(batch) + "_" +
              std::to_string(e),
          2 + e, -1.0 - e);
    }
    auto sentences = poet.MakeSentences(graph, 4, "");
    ASSERT_EQ(14, sentences.size());
    EXPECT_EQ("long_heap_prefix_token_padding_" + std::to_string(batch) +
                  "_0long_heap_ending_token_padding_" + std::to_string(batch) +
                  "_0",
              sentences[0]->text());
  }
}

TEST(RimeCompositionQualityTest, OldPoetSurvivesConverterReloadAcrossDataDirSwitch) {
  // An existing Poet instance must keep its OpenCC converter alive even after
  // deployer directories change and a new Poet reloads TraditionalConverter().
  struct ReloadGrammar : Grammar {
    double Query(const string& context, const string& word, bool rear) override {
      if (context.empty()) return -12;
      if (word == "$") return -10;
      if (context == "塊" && word == "糖") return -1;
      if (context == "块" && word == "汤") return -1;
      if (!rear) return -12;
      if (word == "糖") return -2;
      if (word == "汤") return -4;
      return -12;
    }
  };
  struct ReloadComponent : Grammar::Component {
    Grammar* Create(Config*) override { return new ReloadGrammar; }
  };
  auto& deployer = Service::instance().deployer();
  struct Restore {
    Deployer& deployer;
    path user, shared;
    RimeModule* module;
    ~Restore() {
      deployer.user_data_dir = user;
      deployer.shared_data_dir = shared;
      Registry::instance().Unregister("grammar");
      if (module) module->initialize();
    }
  } restore{deployer, deployer.user_data_dir, deployer.shared_data_dir,
            rime_get_api()->find_module("grammar")};
  Registry::instance().Register("grammar", new ReloadComponent);

  // Create old_poet while poet/opencc/s2t.json is active.
  deployer.user_data_dir = deployer.shared_data_dir = path("poet");
  Poet old_poet(nullptr, nullptr);

  // Switch directories away so a new Poet resets the static converter cache.
  deployer.user_data_dir = deployer.shared_data_dir = path("nonexistent_dir");
  Poet new_poet(nullptr, nullptr);

  // old_poet must still work cleanly in both EvaluateEdge and FinalLines.
  WordGraph graph;
  auto add = [&](int start, int end, const string& text, int code,
                 double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.push_back(code);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  add(0, 4, "一块", 1, -1);
  add(0, 4, "一塊", 1, -1.5);
  add(4, 6, "糖", 2, -1);
  add(4, 6, "汤", 2, -1);
  auto sentences = old_poet.MakeSentences(graph, 6, "");
  ASSERT_GE(sentences.size(), 2);
  EXPECT_EQ("一块糖", sentences[0]->text());
  EXPECT_EQ("一块汤", sentences[1]->text());
  bool found_trad = false;
  for (const auto& sentence : sentences) {
    if (sentence->text() == "一塊糖") {
      found_trad = true;
      break;
    }
  }
  EXPECT_TRUE(found_trad);

  // Switching back and creating another Poet also reloads cleanly.
  deployer.user_data_dir = deployer.shared_data_dir = path("poet");
  Poet reloaded_poet(nullptr, nullptr);
  EXPECT_EQ("一块糖", reloaded_poet.MakeSentence(graph, 6, "")->text());
}

TEST(RimeCompositionQualityTest,
     CompositionalComplementPathPreservedBesideStoredHomophonePhrases) {
  Poet poet(nullptr, nullptr);
  WordGraph graph;
  auto add = [&graph](int start, int end, const string& text,
                      std::initializer_list<int> code, double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.assign(code);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  // Stored homophone phrases (玩的 / 晚的) occupy the first two slots of the
  // winning ending (文件) with zero functional connections. The compositional
  // complement path (爲+處理完+的+文件 -> 未+處理完+的+文件) must still be
  // retained and prefix-swapped without altering model winner #1.
  add(0, 6, "未处理", {1, 2, 3}, -1);
  add(6, 10, "玩的", {4, 5}, -1);
  add(6, 10, "晚的", {4, 5}, -2);
  add(0, 2, "爲", {1}, -1);
  add(0, 2, "未", {1}, -4);
  add(2, 8, "处理完", {2, 3, 4}, -2);
  add(8, 10, "的", {5}, -1.5);
  add(10, 14, "文件", {6, 7}, -1);
  add(10, 14, "稳健", {6, 7}, -3);
  auto sentences = poet.MakeSentences(graph, 14, "");
  ASSERT_GE(sentences.size(), 3);
  EXPECT_EQ("未处理玩的文件", sentences[0]->text());
  bool found_unhandled = false;
  for (const auto& sentence : sentences) {
    if (sentence->text() == "未处理完的文件") {
      found_unhandled = true;
      break;
    }
  }
  EXPECT_TRUE(found_unhandled);

  // Split verb + result complement + particle (未整理 + 完 + 的 + 文件) also
  // earns the same compositional connection as a stored verb-complement phrase.
  graph.clear();
  add(0, 6, "未整理", {1, 2, 3}, -1);
  add(6, 10, "玩的", {4, 5}, -1);
  add(6, 10, "晚的", {4, 5}, -2);
  add(6, 8, "完", {4}, -2.5);
  add(8, 10, "的", {5}, -1);
  add(10, 14, "文件", {6, 7}, -1);
  sentences = poet.MakeSentences(graph, 14, "");
  ASSERT_GE(sentences.size(), 3);
  EXPECT_EQ("未整理玩的文件", sentences[0]->text());
  bool found_unsorted = false;
  for (const auto& sentence : sentences) {
    if (sentence->text() == "未整理完的文件") {
      found_unsorted = true;
      break;
    }
  }
  EXPECT_TRUE(found_unsorted);
}

TEST(RimeCompositionQualityTest,
     CompositionalPathsPreservedAcrossHomophoneEndings) {
  Poet poet(nullptr, nullptr);
  WordGraph graph;
  auto add = [&graph](int start, int end, const string& text,
                      std::initializer_list<int> code, double weight) {
    auto entry = New<DictEntry>();
    entry->text = text;
    entry->code.assign(code);
    entry->weight = weight;
    graph[start][end].push_back(entry);
  };
  // Seven homophone endings fill Pass 2, and flat homophone phrases (玩的/晚的)
  // outrank the compositional path (爲+处理完+的) on every ending. Both the
  // primary ending (人物) and peer homophone ending (任务) must retain their
  // compositional readings (and prefix swaps) for selection without replacing
  // 人物 with 任务.
  add(0, 6, "未处理", {1, 2, 3}, -1);
  add(6, 10, "玩的", {4, 5}, -1);
  add(6, 10, "晚的", {4, 5}, -2);
  add(0, 2, "爲", {1}, -1);
  add(0, 2, "未", {1}, -4);
  add(2, 8, "处理完", {2, 3, 4}, -2);
  add(8, 10, "的", {5}, -1.5);
  add(10, 14, "人物", {6, 7}, -1.0);
  add(10, 14, "任务", {6, 7}, -1.1);
  add(10, 14, "人武", {6, 7}, -3.0);
  add(10, 14, "人无", {6, 7}, -3.1);
  add(10, 14, "壬午", {6, 7}, -3.2);
  add(10, 14, "人五", {6, 7}, -3.3);
  add(10, 14, "人舞", {6, 7}, -3.4);
  auto sentences = poet.MakeSentences(graph, 14, "");
  ASSERT_GE(sentences.size(), 4);
  EXPECT_EQ("未处理玩的人物", sentences[0]->text());
  bool found_character = false;
  bool found_task = false;
  for (const auto& sentence : sentences) {
    if (sentence->text() == "未处理完的人物")
      found_character = true;
    if (sentence->text() == "未处理完的任务")
      found_task = true;
  }
  EXPECT_TRUE(found_character);
  EXPECT_TRUE(found_task);

  // Split verb + complement + particle (未整理 + 完 + 的) across homophone
  // endings also preserves both 人物 and 任务 without displacing model #1.
  graph.clear();
  add(0, 6, "未整理", {1, 2, 3}, -1);
  add(6, 10, "玩的", {4, 5}, -1);
  add(6, 10, "晚的", {4, 5}, -2);
  add(6, 8, "完", {4}, -2.5);
  add(8, 10, "的", {5}, -1);
  add(10, 14, "人物", {6, 7}, -1.0);
  add(10, 14, "任务", {6, 7}, -1.1);
  add(10, 14, "人武", {6, 7}, -3.0);
  add(10, 14, "人无", {6, 7}, -3.1);
  add(10, 14, "壬午", {6, 7}, -3.2);
  add(10, 14, "人五", {6, 7}, -3.3);
  add(10, 14, "人舞", {6, 7}, -3.4);
  sentences = poet.MakeSentences(graph, 14, "");
  ASSERT_GE(sentences.size(), 4);
  EXPECT_EQ("未整理玩的人物", sentences[0]->text());
  found_character = false;
  found_task = false;
  for (const auto& sentence : sentences) {
    if (sentence->text() == "未整理完的人物")
      found_character = true;
    if (sentence->text() == "未整理完的任务")
      found_task = true;
  }
  EXPECT_TRUE(found_character);
  EXPECT_TRUE(found_task);

  // When the dictionary attaches 的 to a three-char object (的问题 beside
  // 的+文体), it must earn the same functional connection as split 的+问题 so
  // the primary ending is not displaced by a secondary homophone ending.
  graph.clear();
  add(0, 6, "未处理", {1, 2, 3}, -1);
  add(6, 10, "玩的", {4, 5}, -1);
  add(6, 10, "晚的", {4, 5}, -2);
  add(0, 2, "爲", {1}, -1);
  add(0, 2, "未", {1}, -4);
  add(2, 8, "处理完", {2, 3, 4}, -2);
  add(8, 10, "的", {5}, -1.5);
  add(8, 14, "的问题", {5, 6, 7}, -2.0);
  add(10, 14, "问题", {6, 7}, -1.0);
  add(10, 14, "文体", {6, 7}, -1.5);
  sentences = poet.MakeSentences(graph, 14, "");
  ASSERT_GE(sentences.size(), 4);
  EXPECT_EQ("未处理玩的问题", sentences[0]->text());
  EXPECT_EQ("爲处理完的问题", sentences[1]->text());
  bool found_problem = false;
  bool found_style = false;
  for (const auto& sentence : sentences) {
    if (sentence->text() == "未处理完的问题")
      found_problem = true;
    if (sentence->text() == "未处理完的文体")
      found_style = true;
  }
  EXPECT_TRUE(found_problem);
  EXPECT_TRUE(found_style);
}
