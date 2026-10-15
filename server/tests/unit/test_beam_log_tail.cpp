#include <gtest/gtest.h>
#include <chrono>
#include "src/beam/log_tail.h"

namespace {
  class BeamLogTail : public testing::Test {
  protected:
    std::filesystem::path path;
    void SetUp() override {
      path = std::filesystem::temp_directory_path() / ("beam-log-tail-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".txt");
    }
    void TearDown() override { std::error_code error; std::filesystem::remove(path, error); }
    void write(const std::string &text) { std::ofstream file(path, std::ios::binary | std::ios::trunc); file << text; }
  };
}

TEST_F(BeamLogTail, MissingAndEmpty) {
  EXPECT_TRUE(beam::logs::read_tail(path).text.empty());
  EXPECT_FALSE(beam::logs::etag(path, true));
  write(""); EXPECT_TRUE(beam::logs::read_tail(path).text.empty());
}
TEST_F(BeamLogTail, ShortFilePreservesNewlinesAndUtf8) {
  const std::string text = "first\r\n\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82\r\nlast";
  write(text); const auto result=beam::logs::read_tail(path);
  EXPECT_EQ(result.text,text); EXPECT_FALSE(result.truncated); EXPECT_EQ(result.bytes_read,text.size());
}
TEST_F(BeamLogTail, LineLimitWithAndWithoutTrailingNewline) {
  for(const auto &suffix : {"", "\n"}) {
    write(std::string("old\none\ntwo\nthree")+suffix);
    const auto result=beam::logs::read_tail(path,100,3);
    EXPECT_EQ(result.text,std::string("one\ntwo\nthree")+suffix); EXPECT_TRUE(result.truncated);
  }
}
TEST_F(BeamLogTail, ByteLimitStartsAtACompleteLine) {
  write("old\n12345678\nlast\n");
  EXPECT_EQ(beam::logs::read_tail(path,5).text,"last\n");
  const auto partial=beam::logs::read_tail(path,10);
  EXPECT_EQ(partial.text,"last\n"); EXPECT_LE(partial.bytes_read,11u); EXPECT_TRUE(partial.truncated);
}
TEST_F(BeamLogTail, HugeLineDoesNotReturnInvalidTextOrReadTheWholeFile) {
  write(std::string(2*1024*1024,'x'));
  const auto result=beam::logs::read_tail(path,1024);
  EXPECT_TRUE(result.text.empty()); EXPECT_TRUE(result.truncated); EXPECT_EQ(result.bytes_read,1025u);
}
TEST_F(BeamLogTail, ValidatorsSeparateScopeAndDetectGrowthAndTruncation) {
  write("first\n"); const auto before=beam::logs::etag(path,true);
  EXPECT_EQ(before,beam::logs::etag(path,true)); EXPECT_NE(before,beam::logs::etag(path,false));
  write("first\nsecond\n"); EXPECT_NE(before,beam::logs::etag(path,true));
  write("x\n"); EXPECT_NE(before,beam::logs::etag(path,true));
}
