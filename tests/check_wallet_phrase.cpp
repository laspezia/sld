// The phrase of a wallet: the words of old programs give the same keys, a mistake is noticed.
#include "check.h"

#include <algorithm>
#include <span>
#include <sstream>

#include "Common/StringTools.h"
#include "CryptoNoteCore/Account.h"
#include "CryptoNoteCore/CryptoNoteBasic.h"
#include "mnemonics/Phrase.h"

namespace {

// Written by the code of build 782: the keys, the phrase of sldw and the phrase of sldwhd. They must never change.
struct Sample {
  const char* spend;
  const char* view;
  const char* old24;
  const char* new25;
};

const Sample SAMPLES[] = {
  {"0100000000000000000000000000000000000000000000000000000000000000",
   "06c0f15cce848179f575821411bac9878ec4f8e5bc173827ba75cb10a63a9605",
   "just just just like like like like like like like like like like like like like like like like like like like like like ",
   "abducts abducts abducts abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey abbey"},
  {"d774cf535aaa3337184971a1a06e680eeae19bb9fa488db504597aa45f0d2d07",
   "25851dca9de6c2ff7bd55fce416c9f954640cda745ea19ec4a0940b849790e0b",
   "burn bold knee friendship plain alas scatter touch collect mark describe daily desert cigarette self frustrate keep goose almost rant devil page make mind ",
   "bawled veered enough hobby pram under oxygen beer roared innocent tequila unplugs pylons lottery eagle wizard android science code twang maze knuckle academy alerts oxygen"},
  {"66e2b971d8c5f3dacc989c5479b27d537ec14c1104cd562900ce817f43917b00",
   "b9877f3f693521f71e7aacceda9f8190334a2510efd0f08949c741b86b880202",
   "flame mind pair realize pressure lust ignore music whenever shimmer chocolate ponder near explore before problem prayer goal summer vein blend weight forgive loose ",
   "hairy alerts later bogeys mammal hesitate fever doorway mobile sleepless oaks using dialect wise amaze eleven network romance goblet kidneys weekday hover jukebox junk romance"},
  {"45ad56a09afac38b6c0147133151d9c7cdbf23f69681afc98c3897952a8ea204",
   "18f3eef8bf62d902b5e18719335219584a6c8928251fcdcb77803a745f88280b",
   "any distant game birthday key good frame former them great lonely wait blow act darkness laugh patience threaten fantasy praise ash warm bound drunk ",
   "autumn misery colony nutshell locker amnesty online village adopt balding examine annoyed eternal deodorant cinema awesome urchins rated medicate skulls haunted corrode nirvana oatmeal balding"},
  {"b0478944439b516372412396a7f1ea57b47d52114559332a6eff4222cfc0340a",
   "0e0da3287d4267a986f2f025b01be5be997121f0e56b97212c1b904cde58ea0e",
   "parent glass joke beauty favorite insult split tomorrow raw crazy problem weep destroy bone large enter men weight haunt salt rare speak alter dart ",
   "evaluate daily jingle costume industrial somewhere ozone gyrate voice goggles eleven nudged gown extra gleeful jargon dying hover jigsaw tissue yodel building uneven verification tissue"},
  {"cb3fa7492938202655f03935678395ec7e27de088a50c4c76eda820d633af00e",
   "b10c2e33b8467c30d546554c85f402568cd19aa9fd9e8e87a7bd8cb699393806",
   "message into beyond home throne eat got serious take victim law square relax everybody embarrass scent lead too self deadly world plain sway sheet ",
   "owls adapt fizzle army zippers ceiling answers spud adrenalin origin upload talent plotting viewpoint winter noted eight afloat eagle when afield pram ladder memoir ceiling"},
};

std::vector<std::string> split(const std::string& text) {
  std::stringstream stream(text);
  std::vector<std::string> result;
  for (std::string word; stream >> word;) {
    result.push_back(word);
  }
  return result;
}

std::string join(const std::vector<std::string>& words, const std::string& between = " ") {
  std::string result;
  for (const std::string& word : words) {
    result += (result.empty() ? "" : between) + word;
  }
  return result;
}

std::string complaint(const std::string& phrase) {
  try {
    Phrase::toKey(phrase);
  } catch (const std::exception& e) {
    return e.what();
  }
  return {};
}

}

TEST("the phrases of old programs give the same keys") {
  for (const Sample& sample : SAMPLES) {
    Crypto::SecretKey key;
    CHECK(Common::podFromHex(sample.spend, key));
    CHECK(Phrase::fromKey(key) == sample.new25);
    CHECK(split(Phrase::fromKey(key)).size() == 25);

    const Phrase::Reading present = Phrase::toKey(sample.new25);
    CHECK(present.key == key && !present.isOld);
    const Phrase::Reading old = Phrase::toKey(sample.old24);
    CHECK(old.key == key && old.isOld);

    // Both programs made the view key in their own way, with one result
    Crypto::SecretKey view;
    CryptoNote::AccountBase::generateViewFromSpend(key, view);
    CHECK(Common::podToHex(view) == sample.view);
    CryptoNote::AccountBase account;
    account.generate_or_recover(key, CryptoNote::NULL_SECRET_KEY, true, false, true);
    CHECK(account.getAccountKeys().spendSecretKey == key && Common::podToHex(account.getAccountKeys().viewSecretKey) == sample.view);
  }
}

TEST("a phrase may be typed as a person writes it down") {
  const Sample& sample = SAMPLES[1];
  const Crypto::SecretKey key = Phrase::toKey(sample.new25).key;
  const std::vector<std::string> words = split(sample.new25);
  std::string numbered;
  for (size_t i = 0; i < words.size(); ++i) {
    numbered += std::to_string(i + 1) + ". " + words[i] + "\r\n";
  }
  CHECK(Phrase::toKey(numbered).key == key);
  CHECK(Phrase::toKey("  " + join(words, " ,  ") + " \t").key == key);
  std::string capital = sample.new25;
  std::transform(capital.begin(), capital.end(), capital.begin(), [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; });
  CHECK(Phrase::toKey(capital).key == key);
  // Three letters are enough to know a word of the present list
  std::vector<std::string> brief = words;
  for (std::string& word : brief) {
    word.resize(3);
  }
  CHECK(Phrase::toKey(join(brief)).key == key);
}

TEST("a mistake in a phrase is noticed and named") {
  // The first sample is one word repeated, there is nothing to tell a mistake by
  for (const Sample& sample : std::span(SAMPLES).subspan(1)) {
    const std::vector<std::string> words = split(sample.new25);
    size_t missed = 0;
    size_t tried = 0;
    for (size_t i = 0; i < words.size(); ++i) {
      for (const char* other : {"zoom", "abbey", "maze", "tissue", "oxygen"}) {
        std::vector<std::string> wrong = words;
        wrong[i] = other;
        if (wrong[i] == words[i]) {
          continue;
        }
        ++tried;
        missed += complaint(join(wrong)).empty();
      }
    }
    // The check word is one of 24, so a wrong word slips through now and then
    CHECK(tried > 100 && missed * 8 < tried);
  }

  const Sample& sample = SAMPLES[2];
  std::vector<std::string> words = split(sample.new25);
  words[6] = "qqqq";
  CHECK(complaint(join(words)).find("Word 7, \"qqqq\"") != std::string::npos);
  words = split(sample.new25);
  words.pop_back();
  CHECK(complaint(join(words)).find("one is missing") != std::string::npos);
  words.pop_back();
  CHECK(complaint(join(words)).find("There are 23") != std::string::npos);
  CHECK(!complaint("").empty());
  // Words of both lists together
  std::vector<std::string> mixed = split(sample.old24);
  mixed[0] = "abducts";
  CHECK(complaint(join(mixed)).find("Word 1") != std::string::npos);
  // A key of zeros has a phrase too, but it is nobody's
  CHECK(!complaint(Phrase::fromKey(CryptoNote::NULL_SECRET_KEY)).empty());
}

int main() { return check::run(); }
