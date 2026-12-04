#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>

namespace tokstress::workload {

/// Short common words, so that a word and its space are about one token of 4 characters (a sizing
/// heuristic only - docs/design.md 2.2).
inline constexpr std::array<std::string_view, 256> kWords = {
    "able", "acid", "age",  "air",  "all",  "and",  "ant",  "any",  "arch", "area", "arm",  "art",
    "ash",  "aunt", "baby", "back", "bag",  "band", "bank", "bar",  "base", "bath", "bay",  "beam",
    "bean", "bear", "bed",  "bee",  "bell", "belt", "bend", "best", "bike", "bill", "bird", "bit",
    "blue", "body", "bone", "book", "boot", "born", "boss", "bow",  "box",  "boy",  "bus",  "cake",
    "call", "calm", "camp", "can",  "cap",  "car",  "card", "care", "cart", "case", "cash", "cat",
    "cell", "chat", "chin", "city", "clay", "clip", "club", "coal", "coat", "code", "coin", "cold",
    "come", "cook", "cool", "copy", "corn", "cost", "crew", "crop", "cut",  "dad",  "dark", "date",
    "day",  "deal", "deep", "deer", "desk", "dish", "dog",  "door", "down", "draw", "dry",  "dust",
    "each", "ear",  "east", "easy", "edge", "egg",  "end",  "even", "exit", "eye",  "face", "fair",
    "far",  "fast", "fat",  "feet", "few",  "film", "find", "fire", "fish", "five", "flag", "flat",
    "flow", "fly",  "fog",  "food", "foot", "fork", "form", "fox",  "free", "frog", "fuel", "full",
    "fun",  "game", "gas",  "gate", "gift", "girl", "glad", "goal", "goat", "gold", "good", "gray",
    "grid", "gun",  "hair", "hall", "hand", "hard", "hat",  "head", "hear", "heat", "help", "hen",
    "high", "hill", "hit",  "hole", "home", "hook", "hope", "hot",  "hour", "huge", "ice",  "inch",
    "iron", "item", "jam",  "jar",  "jet",  "job",  "join", "joke", "just", "keep", "key",  "kid",
    "king", "kiss", "knee", "lake", "lamp", "land", "last", "late", "law",  "lead", "leaf", "leg",
    "less", "life", "lift", "line", "lion", "lip",  "list", "live", "lock", "long", "look", "lost",
    "love", "low",  "luck", "mail", "main", "make", "man",  "map",  "mark", "meal", "mean", "meat",
    "men",  "milk", "mind", "mine", "miss", "mix",  "moon", "more", "much", "mud",  "nail", "name",
    "near", "neck", "nest", "news", "next", "nine", "nose", "note", "now",  "nut",  "off",  "oil",
    "old",  "open", "out",  "oven", "own",  "page", "pain", "pair", "palm", "pan",  "park", "part",
    "past", "path", "pay",  "pen",
};

/// `char_len` characters of random words: 8 random bits per word, so two texts practically never
/// share more than their first few words, and no server can answer one from the other's prompt
/// cache.
[[nodiscard]] inline std::string make_random_text(std::size_t char_len, std::mt19937_64& rng) {
    std::string text;
    text.reserve(char_len + 8);  // the last word may stick out
    while (text.size() < char_len) {
        std::uint64_t bits = rng();
        for (int i = 0; i < 8 && text.size() < char_len; ++i) {
            if (!text.empty()) {
                text += ' ';
            }
            text += kWords[bits & 0xFFU];
            bits >>= 8U;
        }
    }
    text.resize(char_len);
    return text;
}

/// A seed for stream `stream` of `seed`. Unlike `seed + stream`, no two (seed, stream) pairs of
/// practical size coincide, so runs with neighbouring seeds do not repeat each other's prompts.
[[nodiscard]] constexpr std::uint64_t mix_seed(std::uint64_t seed, std::uint64_t stream) noexcept {
    const auto splitmix = [](std::uint64_t x) {  // SplitMix64's finalizer
        x += 0x9E3779B97F4A7C15U;
        x = (x ^ (x >> 30U)) * 0xBF58476D1CE4E5B9U;
        x = (x ^ (x >> 27U)) * 0x94D049BB133111EBU;
        return x ^ (x >> 31U);
    };
    return splitmix(splitmix(seed) ^ stream);
}

}  // namespace tokstress::workload
