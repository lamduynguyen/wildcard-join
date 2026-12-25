#include "aho_corasick/skeleton.h"

namespace aho_corasick {

// --------------------------------------------------------------------------------------------
// Skeleton::Segment

void Skeleton::Segment::Insert(u16 start_pos) {
  literal_offset.emplace_back(start_pos);
  lit_off_p.emplace(start_pos, literal_offset.size() - 1);
}

auto Skeleton::Segment::Contain(u16 start_pos) const -> bool { return lit_off_p.contains(start_pos); }

auto Skeleton::Segment::IsFirstLiteral(u16 start_pos) const -> bool {
  assert(Contain(start_pos));
  return lit_off_p.at(start_pos) == 0;
}

auto Skeleton::Segment::IsLastLiteral(u16 start_pos) const -> bool {
  assert(Contain(start_pos));
  return lit_off_p.at(start_pos) == literal_offset.size() - 1;
}

auto Skeleton::Segment::IsPreviousLiteral(u16 prev_start_pos, u16 start_pos) const -> bool {
  assert(Contain(start_pos));
  auto pos = lit_off_p.at(start_pos);
  return (pos > 0) && (literal_offset[pos - 1] == prev_start_pos);
}

auto Skeleton::Segment::GetNextLiteralOffset(u16 start_pos) const -> u16 {
  assert(!IsLastLiteral(start_pos));
  auto pos = lit_off_p.at(start_pos);
  return literal_offset[pos + 1];
}

// --------------------------------------------------------------------------------------------
// Segment metadata, all in code points

// Code points of a byte span. The caller passes the cleaned span end
// (escape prefixes removed) so tokenization plays no role here.
auto Skeleton::CountCodePoints(const char *begin, const char *end) -> u32 {
  assert(begin <= end);
  auto cnt = 0U;
  auto cur = begin;
  while (cur < end) {
    const auto next = umbra::Utf8::readCodePoint(cur, end);
    cur             = next.next;
    cnt++;
  }
  return cnt;
}

// |B| in code points: longest proper prefix of `lit` (l1_clean_len bytes,
// already escape-stripped, the same bytes fed to the trie) that is also a
// suffix of it. Textbook LPS (KMP failure) loop on the first literal only;
// the chain property of lps makes comparing single code points sufficient,
// no range compares needed.
auto Skeleton::BorderCodePoints(const char *lit, u32 l1_clean_len) -> u32 {
  if (l1_clean_len == 0) { return 0; }
  assert(lit != nullptr);
  const char *const lit_end = lit + l1_clean_len;

  struct Cp {
    u32 start;  // byte offset of the code point within lit
    u32 len;    // byte length of the code point
  };

  std::vector<Cp> cps;
  for (auto p = lit; p < lit_end;) {
    const auto next = umbra::Utf8::readCodePoint(p, lit_end);
    cps.push_back({static_cast<u32>(p - lit), static_cast<u32>(next.next - p)});
    p = next.next;
  }
  const auto cp_cnt = static_cast<u32>(cps.size());

  const auto cp_eq = [&](u32 a, u32 b) {
    return cps[a].len == cps[b].len && std::memcmp(lit + cps[a].start, lit + cps[b].start, cps[a].len) == 0;
  };

  std::vector<u32> lps(cp_cnt, 0);
  for (u32 i = 1; i < cp_cnt; i++) {
    auto k = lps[i - 1];
    while (k > 0 && !cp_eq(k, i)) { k = lps[k - 1]; }
    if (cp_eq(k, i)) { k++; }
    lps[i] = k;
  }
  return lps[cp_cnt - 1];
}

// --------------------------------------------------------------------------------------------
// Skeleton::SpecialMatchEmptyPattern
// Should only be called if the pattern contains only %, _, and escape sequences.

auto Skeleton::SpecialMatchEmptyPattern(const char *p, u32 plen, const char *s, size_t slen,
                                        std::string_view escape_str) -> bool {
  // Use a lightweight Tokenizer just for IsEscaped -- no cursor state needed here
  const Tokenizer tok(p, plen, escape_str);

  auto underscore_cnt = 0U;
  auto has_percent    = false;

  for (auto i = 0U; i < plen; i++) {
    if (tok.IsEscaped(i) && (p[i] == Tokenizer::PERCENTAGE || p[i] == Tokenizer::UNDERSCORE)) {
      continue;  // escaped wildcard -- literal character, not a wildcard
    }
    if (p[i] == Tokenizer::PERCENTAGE) {
      has_percent = true;
    } else if (p[i] == Tokenizer::UNDERSCORE) {
      underscore_cnt++;
    }
  }

  // Count code points in text; each `_` matches exactly one code point
  auto no_cp = 0UL;
  for (auto ptr = s; ptr < s + slen;) {
    auto next = umbra::Utf8::readCodePoint(ptr, s + slen);
    no_cp++;
    ptr = next.next;
  }
  return (no_cp == underscore_cnt) || (no_cp > underscore_cnt && has_percent);
}

// --------------------------------------------------------------------------------------------

/**
 * @brief Walk `count` code points forward from byte offset `from`.
 * @return The byte offset reached, or nullopt if the text ran out first.
 *
 * Every underscore count in a Segment is a count of code points and every
 * offset into the text is a byte offset, and the two are only the same number
 * on text that happens to be ASCII. Everything that converts one into the
 * other goes through here, instead of three callers doing the arithmetic
 * themselves.
 */
static auto Utf8Advance(const char *text, u64 text_length, u64 from, u32 count) -> std::optional<u64> {
  auto cur = from;
  for (auto idx = 0U; idx < count; idx++) {
    if (cur >= text_length) { return std::nullopt; }
    const auto next = umbra::Utf8::readCodePoint(text + cur, text + text_length);
    cur += static_cast<u64>(next.next - (text + cur));
  }
  return cur;
}

void Skeleton::FoldLiteralFreeSegments() {
  if (seg_.size() < 2) { return; }

  // Segment 0 folds forward, because it has no predecessor to fold into. Its
  // underscores become leading underscores of what follows, and the `%` that
  // separated them is what lets the merged segment still start anywhere.
  // `__%a` becomes `%__a`, and both mean "at least two code points, then a".
  //
  // Both counts, not just the suffix. A literal free segment out of the
  // constructor has everything in its suffix, but two of them in a row means
  // the second one is carrying the first one's underscores in its prefix by
  // the time it is looked at, and `__%_%aa` has to keep all three.
  while (seg_.size() > 1 && !seg_[0].HasLiteral()) {
    seg_[1].prefix_underscore_cnt += seg_[0].prefix_underscore_cnt + seg_[0].suffix_underscore_cnt;
    seg_[1].has_prefix_percent = true;
    seg_.erase(seg_.begin());
  }

  // Everything else folds backward, into the trailing underscores of its
  // predecessor. The predecessor keeps has_suffix_percent, which it already
  // has, since a `%` is what put a segment boundary there in the first place.
  for (auto idx = 1U; idx < seg_.size();) {
    if (seg_[idx].HasLiteral()) {
      idx++;
      continue;
    }
    seg_[idx - 1].suffix_underscore_cnt += seg_[idx].prefix_underscore_cnt + seg_[idx].suffix_underscore_cnt;
    seg_.erase(seg_.begin() + idx);
  }

  // The counts above moved, and max_underscore_cnt still feeds the matching
  // logic, so it has to cover them again.
  for (auto &segment : seg_) {
    segment.max_underscore_cnt =
      std::max({segment.max_underscore_cnt, segment.prefix_underscore_cnt, segment.suffix_underscore_cnt});
  }
}

// Capacity bound on the FIFO cache: at most ceil(l / p) partial states of a
// segment can be live at once. Each lives at most l (segment length in code
// points) and births are at least p = |L1| - |B| apart, where B is L1's
// longest border (KMP logic on L1 only). Segments during folding are handled
// by the fact that folding only ever moves underscores across a `%`, and the
// pre-fold segments' bound is subsumed by the merged segment's cp_len.
auto Skeleton::FifoCapForSegment(const Skeleton::Segment &seg) -> u64 {
  assert(seg.l1_period > 0);
  return (seg.cp_len + seg.l1_period - 1) / seg.l1_period;
}

auto Skeleton::InitializeMatcher() const -> Matcher {
  assert(!seg_.empty());
  return Matcher(FifoCapForSegment(seg_[0]));
}

void Skeleton::ResetMatcher(Matcher &matcher) const {
  assert(!seg_.empty());
  matcher.Reset(FifoCapForSegment(seg_[0]));
}

auto Skeleton::SegmentTailEnd(const MatchingOutputType &ac_match, u64 curr_segment_idx, const char *text,
                              u64 text_length) const -> std::optional<u64> {
  // The trailing `_`s impose a minimum-length tail constraint whether or not
  // the segment has a `%` after it: there must be at least
  // suffix_underscore_cnt code points between the end of the last literal and
  // the end of the text.
  return Utf8Advance(text, text_length, ac_match.text_start_pos + ac_match.literal_len,
                     seg_[curr_segment_idx].suffix_underscore_cnt);
}

/**
 * We can only satisfy the last-literal check, i.e., advance to the next segment, if:
 * - Current segment is not the last one of the skeleton, OR
 * - Current segment is the last one and has a Tokenizer::PERCENTAGE suffix, OR
 * - Current segment is the last one, has no Tokenizer::PERCENTAGE suffix, and the remaining text
 *   exactly matches the trailing underscores of this segment.
 */
auto Skeleton::ValidLastLiteral(u64 curr_segment_idx, u64 tail_end, u64 text_length) const -> bool {
  if (curr_segment_idx + 1 < seg_.size()) { return true; }  // more segments remain
  if (seg_.back().has_suffix_percent) { return true; }      // trailing % absorbs any further bytes
  return tail_end == text_length;
}

// --------------------------------------------------------------------------------------------
// Matcher
auto Matcher::TryMatchingLiteral(const Skeleton &sket, const MatchingOutputType &ac_match, u64 curr_cp_index,
                                 DelayedMatchQueue &delay_queue, const char *text, u64 text_len) -> bool {
  const auto &segment = sket[segment_idx_];
  const auto pat_pos  = ac_match.pattern_index.start_pos;

  // Guard: this AC hit must belong to the current segment and respect the min text position
  if (segment_idx_ >= sket.seg_.size() || !segment.Contain(pat_pos) || ac_match.text_start_pos < min_text_start_pos_) {
    return false;
  }

  // Validate positional fit:
  // - First literal -- anchored at text start (no prefix %), or freely placed (with prefix %)
  // - Non-first literal -- previous literal must exist at the exact expected gap (diff)
  SlotHandle slot_handle = 0;
  if (segment.IsFirstLiteral(pat_pos)) {
    // The segment may begin no earlier than min_text_start_pos_, and its
    // leading underscores eat that many code points before the first literal
    // is allowed to start. head_end is the earliest byte offset the literal
    // can sit at. Both branches used to compare against a pattern byte offset
    // instead, which is the same number only on ASCII text.
    const auto head_end = Utf8Advance(text, text_len, min_text_start_pos_, segment.prefix_underscore_cnt);
    if (!head_end.has_value()) { return false; }
    if (segment.has_prefix_percent) {
      // With prefix %: anywhere at or after head_end.
      if (ac_match.text_start_pos < *head_end) { return false; }
    } else if (segment_idx_ != 0 || ac_match.text_start_pos != *head_end) {
      // Without: anchored, so exactly there. Only segment 0 can lack a
      // prefix %, the rest have one by construction.
      return false;
    }
    if (!segment.IsLastLiteral(pat_pos)) { slot_handle = ReserveSlot(); }
  } else {
    const auto diff = ac_match.text_start_pos - pat_pos;
    u64 prev_pat_cursor = 0;
    if (!Take(diff, slot_handle, prev_pat_cursor)) { return false; }
    if (!segment.IsPreviousLiteral(static_cast<u16>(prev_pat_cursor), pat_pos)) {
      RemoveSlot(slot_handle);
      return false;
    }
    if (segment.IsLastLiteral(pat_pos)) { RemoveSlot(slot_handle); }
  }

  // Schedule the next literal's window if this is not the last literal in the segment.
  // The delay = number of `_` between this literal and the next literal/end of pattern.
  if (!segment.IsLastLiteral(pat_pos)) {
    const auto next_offset    = segment.GetNextLiteralOffset(pat_pos);
    const auto underscore_cnt = next_offset - pat_pos - ac_match.literal_len;
    assert(next_offset >= pat_pos + ac_match.literal_len);
    delay_queue.Schedule(ac_match.pattern_index.pattern_id, underscore_cnt + curr_cp_index, next_offset, pat_pos,
                         slot_handle);
  }

  return true;
}

auto Matcher::AdvanceNextSegment(const Skeleton &sket, u64 min_text_next_start_pos) -> bool {
  segment_idx_++;
  min_text_start_pos_ = min_text_next_start_pos;
  if (segment_idx_ < sket.Size()) {
    match_.Reset(Skeleton::FifoCapForSegment(sket[segment_idx_]));
    return true;
  }
  return false;
}

}  // namespace aho_corasick
