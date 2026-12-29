#ifndef YUNTYPE_CORE_PINYIN_UTIL_H
#define YUNTYPE_CORE_PINYIN_UTIL_H

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

namespace yuntype {

enum class RouteMode {
    Auto = 0,
    ForceLocal = 1,
    ForceCloud = 2,
};

struct RoutingMarkers {
    std::string_view forceLocal = ",,";
    std::string_view forceCloud = ";;";
};

struct ParsedRoute {
    RouteMode mode = RouteMode::Auto;
    std::string query;
};

struct ReplaceablePinyinRange {
    std::string text;
    std::size_t beforeBytes = 0;
    std::size_t afterBytes = 0;

    bool empty() const {
        return text.empty();
    }
};

inline bool hasAsciiAlpha(std::string_view s) {
    for (unsigned char c : s) {
        if (std::isalpha(c)) {
            return true;
        }
    }
    return false;
}

inline bool isAllAsciiGraphicOrSpace(std::string_view s) {
    if (s.empty()) {
        return false;
    }
    for (unsigned char c : s) {
        if (c < 0x20 || c > 0x7E) {
            return false;
        }
    }
    return true;
}

namespace detail {

inline std::string_view normalizeMarker(std::string_view marker) {
    while (!marker.empty() && std::isspace(static_cast<unsigned char>(marker.front()))) {
        marker.remove_prefix(1);
    }
    while (!marker.empty() && std::isspace(static_cast<unsigned char>(marker.back()))) {
        marker.remove_suffix(1);
    }
    for (unsigned char c : marker) {
        if (c <= 0x20 || c > 0x7E) {
            return {};
        }
    }
    return marker;
}

struct OrderedMarkers {
    std::array<std::pair<RouteMode, std::string_view>, 2> items{};
    std::size_t count = 0;

    bool empty() const {
        return count == 0;
    }
    const std::pair<RouteMode, std::string_view> *begin() const {
        return items.data();
    }
    const std::pair<RouteMode, std::string_view> *end() const {
        return items.data() + count;
    }
};

inline OrderedMarkers orderedMarkers(const RoutingMarkers &markers) {
    OrderedMarkers out;
    const std::string_view local = normalizeMarker(markers.forceLocal);
    const std::string_view cloud = normalizeMarker(markers.forceCloud);
    if (!local.empty()) {
        out.items[out.count++] = {RouteMode::ForceLocal, local};
    }
    if (!cloud.empty() && cloud != local) {
        out.items[out.count++] = {RouteMode::ForceCloud, cloud};
    }
    // Match longer marker first so e.g. ";;" is not shadowed by ";".
    if (out.count == 2 && out.items[1].second.size() > out.items[0].second.size()) {
        std::swap(out.items[0], out.items[1]);
    }
    return out;
}

inline std::string_view trimHorizontalSpaceLeft(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
        s.remove_prefix(1);
    }
    return s;
}

inline std::string_view trimHorizontalSpaceRight(std::string_view s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
        s.remove_suffix(1);
    }
    return s;
}

} // namespace detail

// Parse an optional leading, trailing, or paired force-local / force-cloud marker.
// Preserves `raw` verbatim when no marker matches.
inline ParsedRoute parseRoute(std::string_view raw, RoutingMarkers markers = {}) {
    const auto list = detail::orderedMarkers(markers);
    if (list.empty() || raw.empty()) {
        return {RouteMode::Auto, std::string(raw)};
    }
    const std::string_view leftTrimmed = detail::trimHorizontalSpaceLeft(raw);
    for (const auto &[mode, mark] : list) {
        if (leftTrimmed.starts_with(mark)) {
            std::string_view rest =
                detail::trimHorizontalSpaceLeft(leftTrimmed.substr(mark.size()));
            // Also strip a matching closing marker when paired (e.g. ";;wo zai;;" or ",,wo zai,,").
            const std::string_view rightTrimmed = detail::trimHorizontalSpaceRight(rest);
            if (rightTrimmed.ends_with(mark)) {
                rest = detail::trimHorizontalSpaceRight(
                    rightTrimmed.substr(0, rightTrimmed.size() - mark.size()));
            }
            return {mode, std::string(rest)};
        }
    }
    const std::string_view rightTrimmed = detail::trimHorizontalSpaceRight(raw);
    for (const auto &[mode, mark] : list) {
        if (rightTrimmed.ends_with(mark)) {
            std::string_view rest = rightTrimmed.substr(0, rightTrimmed.size() - mark.size());
            rest = detail::trimHorizontalSpaceRight(detail::trimHorizontalSpaceLeft(rest));
            return {mode, std::string(rest)};
        }
    }
    return {RouteMode::Auto, std::string(raw)};
}

namespace detail {

struct MarkerWindow {
    std::size_t start;
    std::size_t end;
    bool paired;
};

// Pair consecutive matching tokens left-to-right, never reusing a closing token
// as the next opener. Outside a pair, bound ordinary extraction by its neighbors.
inline MarkerWindow markerWindow(std::string_view text, std::size_t cursor,
                                 const OrderedMarkers &markers) {
    std::size_t start = 0;
    std::size_t open = 0;
    std::string_view pending;
    for (std::size_t i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i]);
        // In-place deletion counts ASCII bytes as characters. Never pair across
        // a line break, a control character or a multibyte character.
        if (c < 0x20 || c > 0x7e) {
            pending = {};
            ++i;
            continue;
        }
        std::string_view token;
        for (const auto &[mode, mark] : markers) {
            if (text.substr(i).starts_with(mark)) {
                token = mark;
                break;
            }
        }
        if (token.empty()) {
            ++i;
            continue;
        }
        if (token != pending) {
            pending = token;
            open = i;
        } else {
            const std::size_t end = i + token.size();
            if (cursor < open) {
                return {start, open, false};
            }
            if (cursor <= end) {
                // An empty or numeric pair must not borrow letters from outside.
                if (!hasAsciiAlpha(text.substr(open + token.size(), i - open - token.size()))) {
                    return {cursor, cursor, true};
                }
                return {open, end, true};
            }
            start = end;
            pending = {};
        }
        i += token.size();
    }
    return {start, text.size(), false};
}

// Ordinary suffix extraction, including unpaired leading or trailing markers.
inline std::string unpairedSuffix(std::string_view buffer, RoutingMarkers markers,
                                  const OrderedMarkers &list) {
    if (buffer.empty()) {
        return {};
    }

    // 1. Preserve a trailing suffix marker (ignoring trailing spaces) during boundary scanning.
    std::size_t scanEnd = buffer.size();
    if (!list.empty()) {
        std::size_t rEnd = buffer.size();
        while (rEnd > 0 && buffer[rEnd - 1] == ' ') {
            --rEnd;
        }
        const std::string_view rView = buffer.substr(0, rEnd);
        for (const auto &[mode, mark] : list) {
            if (rView.ends_with(mark)) {
                scanEnd = rEnd - mark.size();
                break;
            }
        }
    }

    // 2. Find the last shell/command/non-ASCII boundary before scanEnd.
    constexpr std::string_view kBoundaries = "\"'`([{=|><$&\\/";
    std::size_t start = 0;
    for (std::size_t i = 0; i < scanEnd; ++i) {
        const unsigned char c = static_cast<unsigned char>(buffer[i]);
        if (c < 0x20 || c >= 0x80 ||
            kBoundaries.find(static_cast<char>(c)) != std::string_view::npos) {
            start = i + 1;
        }
    }
    while (start > 0 && start < scanEnd && buffer[start] == ' ') {
        ++start;
    }

    // 3. If a custom marker uses boundary chars (e.g. "//") and sits immediately before `start`,
    //    include it when preceded by start-of-buffer, space, control, or non-ASCII text.
    if (start > 0 && !list.empty()) {
        std::size_t beforeSpaces = start;
        while (beforeSpaces > 0 && buffer[beforeSpaces - 1] == ' ') {
            --beforeSpaces;
        }
        const std::string_view beforeView = buffer.substr(0, beforeSpaces);
        for (const auto &[mode, mark] : list) {
            if (beforeView.ends_with(mark)) {
                const std::size_t mPos = beforeSpaces - mark.size();
                const bool cleanBefore = (mPos == 0) ||
                                         static_cast<unsigned char>(buffer[mPos - 1]) <= 0x20 ||
                                         static_cast<unsigned char>(buffer[mPos - 1]) >= 0x80;
                if (cleanBefore) {
                    start = mPos;
                    break;
                }
            }
        }
    }

    // 4. Cut right before the last space-preceded (or leading) prefix marker that has ASCII letters
    // after it.
    if (!list.empty() && start < scanEnd) {
        std::size_t bestPrefix = std::string_view::npos;
        for (std::size_t i = start; i < scanEnd; ++i) {
            if (i != start && buffer[i - 1] != ' ') {
                continue;
            }
            for (const auto &[mode, mark] : list) {
                if (i + mark.size() <= scanEnd && buffer.substr(i, mark.size()) == mark &&
                    hasAsciiAlpha(buffer.substr(i + mark.size(), scanEnd - (i + mark.size())))) {
                    bestPrefix = i;
                    break;
                }
            }
        }
        if (bestPrefix != std::string_view::npos) {
            start = bestPrefix;
        }
    }

    const std::string_view candidate = buffer.substr(start);
    const ParsedRoute parsed = parseRoute(candidate, markers);
    const std::string_view effective =
        (parsed.mode == RouteMode::Auto) ? candidate : std::string_view(parsed.query);
    if (!hasAsciiAlpha(effective)) {
        return {};
    }
    return std::string(candidate);
}

} // namespace detail

// Extract the replaceable ASCII pinyin range around the cursor (both before and after).
// A pair touching the cursor takes precedence. Otherwise keep the draft-box guard:
// do not pull in unrelated text to the right of an empty input.
inline ReplaceablePinyinRange extractReplaceablePinyinAroundCursor(std::string_view before,
                                                                   std::string_view after,
                                                                   RoutingMarkers markers = {}) {
    const auto list = detail::orderedMarkers(markers);
    if (!list.empty()) {
        // Scan across the split so even a cursor inside a marker sees the same pair.
        std::string joined;
        std::string_view text = before;
        if (!after.empty()) {
            joined.reserve(before.size() + after.size());
            joined.append(before).append(after);
            text = joined;
        }
        const auto [start, end, paired] = detail::markerWindow(text, before.size(), list);
        if (paired) {
            return {std::string(text.substr(start, end - start)), before.size() - start,
                    end - before.size()};
        }
        after = after.substr(0, end - before.size());
        before.remove_prefix(start);
    }
    if (after.empty()) {
        std::string text = detail::unpairedSuffix(before, markers, list);
        const std::size_t n = text.size();
        return ReplaceablePinyinRange{std::move(text), n, 0};
    }

    constexpr std::string_view kLeftBoundaries = "\"'`([{=|><$&\\/";
    constexpr std::string_view kRightBoundaries = "\"'`()[]{}|=><$&\\/";

    // 1. Find left hard boundary in `before`.
    std::size_t leftStart = 0;
    for (std::size_t i = 0; i < before.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(before[i]);
        if (c < 0x20 || c >= 0x80 ||
            kLeftBoundaries.find(static_cast<char>(c)) != std::string_view::npos) {
            leftStart = i + 1;
        }
    }
    while (leftStart > 0 && leftStart < before.size() && before[leftStart] == ' ') {
        ++leftStart;
    }
    if (leftStart > 0 && !list.empty()) {
        std::size_t beforeSpaces = leftStart;
        while (beforeSpaces > 0 && before[beforeSpaces - 1] == ' ') {
            --beforeSpaces;
        }
        const std::string_view beforeView = before.substr(0, beforeSpaces);
        for (const auto &[mode, mark] : list) {
            if (beforeView.ends_with(mark)) {
                const std::size_t mPos = beforeSpaces - mark.size();
                const bool cleanBefore = (mPos == 0) ||
                                         static_cast<unsigned char>(before[mPos - 1]) <= 0x20 ||
                                         static_cast<unsigned char>(before[mPos - 1]) >= 0x80;
                if (cleanBefore) {
                    leftStart = mPos;
                    break;
                }
            }
        }
    }

    const std::string_view left = before.substr(leftStart);

    // 2. Determine whether `before` already ends with a closing suffix marker, or a marker
    //    straddles the cursor (e.g. ";|;wo zai" or "wo zai;|; world").
    std::size_t rightStart = 0;
    std::size_t rightEnd = 0;
    bool stopRightImmediately = false;
    bool endedWithClosingMarker = false;
    bool straddledOpening = false;
    bool seenAlpha = hasAsciiAlpha(left);

    if (!list.empty()) {
        // Check if `left` already ends with a closing marker right before cursor.
        for (const auto &[mode, mark] : list) {
            if (left.ends_with(mark)) {
                const std::string_view beforeMark = left.substr(0, left.size() - mark.size());
                const bool nextIsAlpha =
                    !after.empty() && std::isalpha(static_cast<unsigned char>(after.front()));
                const bool precededBySpace = !beforeMark.empty() && beforeMark.back() == ' ';
                if (hasAsciiAlpha(beforeMark) && !(precededBySpace && nextIsAlpha)) {
                    stopRightImmediately = true;
                    endedWithClosingMarker = true;
                }
                break;
            }
        }

        // Check if a multi-char marker straddles the cursor.
        if (!stopRightImmediately && !left.empty()) {
            for (const auto &[mode, mark] : list) {
                if (mark.size() < 2) {
                    continue;
                }
                for (std::size_t split = 1; split < mark.size(); ++split) {
                    const std::string_view p = mark.substr(0, split);
                    const std::string_view s = mark.substr(split);
                    if (left.ends_with(p) && after.starts_with(s)) {
                        const std::string_view beforeP = left.substr(0, left.size() - split);
                        const bool nextIsAlpha =
                            after.size() > s.size() &&
                            std::isalpha(static_cast<unsigned char>(after[s.size()]));
                        const bool precededBySpace = !beforeP.empty() && beforeP.back() == ' ';
                        if (hasAsciiAlpha(beforeP) && !(precededBySpace && nextIsAlpha)) {
                            rightEnd = s.size();
                            stopRightImmediately = true;
                            endedWithClosingMarker = true;
                        } else {
                            rightStart = s.size();
                            straddledOpening = true;
                            seenAlpha = false;
                        }
                        break;
                    }
                }
                if (stopRightImmediately || straddledOpening) {
                    break;
                }
            }
        }
    }

    // 3. Scan forward into `after` until a hard boundary or closing/next-segment marker.
    if (!stopRightImmediately) {
        std::size_t i = rightStart;
        bool stopped = false;
        while (i < after.size()) {
            bool matchedMarker = false;
            for (const auto &[mode, mark] : list) {
                if (i + mark.size() <= after.size() && after.substr(i, mark.size()) == mark) {
                    const char prevChar =
                        (i > 0) ? after[i - 1] : (left.empty() ? '\0' : left.back());
                    const bool nextIsAlpha =
                        (i + mark.size() < after.size()) &&
                        std::isalpha(static_cast<unsigned char>(after[i + mark.size()]));
                    const bool precededBySpaceOrStart = (prevChar == ' ' || prevChar == '\0');
                    if (!seenAlpha) {
                        // Opening prefix marker at start of segment (e.g. "|;;wo zai").
                        i += mark.size();
                        matchedMarker = true;
                        break;
                    }
                    if (i == 0 && precededBySpaceOrStart && nextIsAlpha) {
                        // Cursor sits right before a new prefix marker (e.g. "hello |;;qiming").
                        i += mark.size();
                        seenAlpha = false;
                        matchedMarker = true;
                        break;
                    }
                    if (i > 0 && prevChar == ' ' && nextIsAlpha) {
                        // A separate prefix-marked segment begins further right: stop before it.
                        rightEnd = i;
                        stopped = true;
                        matchedMarker = true;
                        break;
                    }
                    // Closing suffix marker (e.g. "wo| zai;; world"): include marker and stop.
                    rightEnd = i + mark.size();
                    endedWithClosingMarker = true;
                    stopped = true;
                    matchedMarker = true;
                    break;
                }
            }
            if (stopped) {
                break;
            }
            if (matchedMarker) {
                continue;
            }
            const unsigned char c = static_cast<unsigned char>(after[i]);
            if (c < 0x20 || c >= 0x80 ||
                kRightBoundaries.find(static_cast<char>(c)) != std::string_view::npos) {
                rightEnd = i;
                stopped = true;
                break;
            }
            if (std::isalpha(c)) {
                seenAlpha = true;
            }
            ++i;
        }
        if (!stopped) {
            rightEnd = after.size();
        }
        if (!endedWithClosingMarker) {
            while (rightEnd > rightStart && after[rightEnd - 1] == ' ') {
                --rightEnd;
            }
        }
    }

    const std::string_view right = after.substr(0, rightEnd);

    // 4. Anti-accidental-swallow guard: when there are no letters before cursor, only pull from
    //    `after` if there is an explicit routing marker at/around the cursor.
    const bool hasLeftAlpha = hasAsciiAlpha(left);
    bool leftHasPrefixMarker = false;
    bool rightStartsWithMarker = false;
    if (!list.empty()) {
        const std::string_view leftTrim = detail::trimHorizontalSpaceLeft(left);
        for (const auto &[mode, mark] : list) {
            if (leftTrim.starts_with(mark)) {
                leftHasPrefixMarker = true;
            }
            if (right.starts_with(mark)) {
                rightStartsWithMarker = true;
            }
        }
    }
    if (!hasLeftAlpha && !leftHasPrefixMarker && !rightStartsWithMarker && !straddledOpening) {
        return {};
    }

    // 5. Combine window and cut at the last space-preceded prefix marker at or before cursor.
    std::string window;
    window.reserve(left.size() + right.size());
    window.append(left);
    window.append(right);
    std::size_t beforeBytes = left.size();
    std::size_t afterBytes = right.size();

    if (!list.empty() && !window.empty()) {
        std::size_t scanEnd = window.size();
        {
            std::size_t rEnd = window.size();
            while (rEnd > 0 && window[rEnd - 1] == ' ') {
                --rEnd;
            }
            const std::string_view rView(window.data(), rEnd);
            for (const auto &[mode, mark] : list) {
                if (rView.ends_with(mark)) {
                    scanEnd = rEnd - mark.size();
                    break;
                }
            }
        }
        std::size_t bestPrefix = std::string_view::npos;
        const std::size_t maxCut = std::min(beforeBytes, scanEnd);
        for (std::size_t i = 0; i <= maxCut; ++i) {
            if (i != 0 && window[i - 1] != ' ') {
                continue;
            }
            for (const auto &[mode, mark] : list) {
                if (i + mark.size() <= scanEnd &&
                    std::string_view(window).substr(i, mark.size()) == mark &&
                    hasAsciiAlpha(std::string_view(window).substr(i + mark.size(),
                                                                  scanEnd - (i + mark.size())))) {
                    bestPrefix = i;
                    break;
                }
            }
        }
        if (bestPrefix != std::string_view::npos && bestPrefix > 0) {
            window.erase(0, bestPrefix);
            beforeBytes -= bestPrefix;
        }
    }

    const ParsedRoute parsed = parseRoute(window, markers);
    const std::string_view effective = (parsed.mode == RouteMode::Auto)
                                           ? std::string_view(window)
                                           : std::string_view(parsed.query);
    if (!hasAsciiAlpha(effective)) {
        return {};
    }
    return ReplaceablePinyinRange{std::move(window), beforeBytes, afterBytes};
}

inline std::string extractReplaceablePinyinSuffix(std::string_view buffer,
                                                  RoutingMarkers markers = {}) {
    return extractReplaceablePinyinAroundCursor(buffer, {}, markers).text;
}

} // namespace yuntype

#endif
