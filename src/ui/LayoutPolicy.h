#pragma once

namespace tx {

struct TermSize {
    int cols = 80;
    int rows = 24;
};

// Derive the terminal grid from the available client area. A terminal can
// never have fewer than these values; tiny windows must still be usable.
inline TermSize termSizeFor(int clientW, int clientH, int tabH, int statusH,
                            int cellW, int cellH) {
    const int width = clientW > 200 ? clientW : 200;
    const int height = clientH - tabH - statusH > 120 ? clientH - tabH - statusH : 120;
    if (cellW < 1) cellW = 1;
    if (cellH < 1) cellH = 1;
    TermSize s;
    s.cols = width / cellW > 20 ? width / cellW : 20;
    s.rows = height / cellH > 6 ? height / cellH : 6;
    return s;
}

// The remote PTY is created with a size, but some shells (bash in particular)
// cache COLUMNS/LINES before processing the first window-change request. We
// therefore resend the size as soon as the first output arrives. This decides
// whether that resend is actually needed.
inline bool needsResizeOnFirstOutput(int createdCols, int createdRows,
                                     int currentCols, int currentRows) {
    return createdCols != currentCols || createdRows != currentRows;
}

// Number of columns `ls` would use for the given entry count and width when
// entries are laid out left-to-right in column-major order (Linux default).
// Returns at least 1.
inline int lsColumnCount(int entryCount, int cols, int widestName) {
    if (entryCount <= 0 || cols <= 0) return 1;
    if (widestName < 1) widestName = 1;
    const int withGap = widestName + 2;
    int n = cols / withGap;
    if (n < 1) n = 1;
    if (n > entryCount) n = entryCount;
    return n;
}

} // namespace tx
