#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

// scripts/changelog_section.sh, which the release workflow takes the release notes from.

namespace {

struct Result {
    int exit_code = -1;
    std::string out;
    std::string err;
};

class ChangelogSection : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = std::filesystem::temp_directory_path() /
               ("tokstress_changelog_" + std::to_string(::getpid()));
        std::filesystem::create_directories(dir_);
        std::ofstream(dir_ / "CHANGELOG.md") << "# Changelog\n"
                                                "\n"
                                                "## [Unreleased]\n"
                                                "\n"
                                                "## [0.3.10] - 2026-12-13\n"
                                                "\n"
                                                "- Ten.\n"
                                                "\n"
                                                "## [0.3.1] - 2026-12-12\n"
                                                "\n"
                                                "### Added\n"
                                                "\n"
                                                "- One `--flag`, see [0.3.0].\n"
                                                "\n"
                                                "### Fixed\n"
                                                "\n"
                                                "- Two.\n"
                                                "\n"
                                                "## [0.3.0] - 2026-12-11\n"
                                                "\n"
                                                "- Last.\n";
    }
    void TearDown() override { std::filesystem::remove_all(dir_); }

    /// Runs the script with `args`, then the test's changelog if `with_file`.
    [[nodiscard]] Result run(const std::string& args, bool with_file = true) const {
        std::string command =
            std::string("\"") + TOKSTRESS_SCRIPTS_DIR + "/changelog_section.sh\" " + args;
        if (with_file) {
            command += " \"" + (dir_ / "CHANGELOG.md").string() + "\"";
        }
        command += " > \"" + (dir_ / "out").string() + "\" 2> \"" + (dir_ / "err").string() + "\"";
        const int status = std::system(command.c_str());
        return {WIFEXITED(status) ? WEXITSTATUS(status) : -1, read("out"), read("err")};
    }

private:
    [[nodiscard]] std::string read(const std::string& name) const {
        std::ifstream file(dir_ / name);
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }

    std::filesystem::path dir_;
};

}  // namespace

TEST_F(ChangelogSection, PrintsOnlyThatVersionWithoutItsHeading) {
    const Result r = run("0.3.1");
    EXPECT_EQ(r.exit_code, 0) << r.err;
    EXPECT_EQ(r.out, "### Added\n\n- One `--flag`, see [0.3.0].\n\n### Fixed\n\n- Two.\n");
}

TEST_F(ChangelogSection, PrintsTheLastSection) {
    const Result r = run("0.3.0");
    EXPECT_EQ(r.exit_code, 0) << r.err;
    EXPECT_EQ(r.out, "- Last.\n");
}

TEST_F(ChangelogSection, FailsIfTheSectionIsMissing) {
    // 0.3 is a prefix of other versions; the dots are not wildcards.
    for (const char* version : {"9.9.9", "0.3", "0x3x1", "v0.3.1"}) {
        const Result r = run(version);
        EXPECT_EQ(r.exit_code, 1) << version;
        EXPECT_EQ(r.out, "") << version;
        EXPECT_NE(r.err.find(std::string("no section [") + version + "]"), std::string::npos)
            << r.err;
    }
}

TEST_F(ChangelogSection, FailsIfTheSectionIsEmpty) {
    const Result r = run("Unreleased");
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_EQ(r.out, "");
}

TEST_F(ChangelogSection, FailsWithoutAVersionOrAFile) {
    EXPECT_EQ(run("", false).exit_code, 2);
    EXPECT_NE(run("0.3.1 /nonexistent/CHANGELOG.md", false).exit_code, 0);
}

TEST_F(ChangelogSection, ReadsTheProjectsChangelogByDefault) {
    const Result r = run(TOKSTRESS_EXPECTED_VERSION, false);
    EXPECT_EQ(r.exit_code, 0) << r.err;
    EXPECT_NE(r.out, "");
}
