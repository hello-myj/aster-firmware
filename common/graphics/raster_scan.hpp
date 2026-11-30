#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace soft3d {

// Coordinates are 16.16 fixed point. Include pixels on the edges, just like
// the legacy triangle fan, so merging adjacent triangles cannot open a seam.
inline constexpr int64_t scanUnit = 1 << 16;

struct BspScanEdge {
    int64_t atLeft;
    int64_t stepX;
    int64_t stepY;

    bool Intersect(int& first, int& last) const
    {
        if (stepX == 0) return atLeft >= 0;
        if (stepX > 0) {
            if (atLeft + stepX * first >= 0) return true;
            if (atLeft + stepX * last < 0) return false;
            first = static_cast<int>((-atLeft + stepX - 1) / stepX);
        } else {
            if (atLeft + stepX * last >= 0) return true;
            if (atLeft + stepX * first < 0) return false;
            last = static_cast<int>(atLeft / -stepX);
        }
        return true;
    }
};

struct BspIncrementalEdge {
    int32_t quotient = 0;
    int32_t rowQuotient = 0;
    uint32_t divisor = 0;
    uint32_t remainder = 0;
    uint32_t rowRemainder = 0;

    BspIncrementalEdge() = default;
    explicit BspIncrementalEdge(const BspScanEdge& edge)
    {
        // Only used on the active, non-horizontal chains of a checked
        // convex polygon. The edge's X and Y steps are multiples of 65536.
        // Dropping those constant low bits preserves the floor quotient.
        const auto dx = edge.stepX / scanUnit;
        const auto denominator = static_cast<int32_t>(dx < 0 ? -dx : dx);
        divisor = static_cast<uint32_t>(denominator);
        const int64_t initial = edge.atLeft >> 16;
        const int64_t initialQuotient = initial / denominator;
        const auto initialRemainder = static_cast<int32_t>(initial - initialQuotient * denominator);
        // An active edge intersects the row within the checked coordinate
        // range. Its quotient fits in 32 bits even near a clip boundary.
        quotient = static_cast<int32_t>(initialQuotient) - (initialRemainder < 0);
        remainder = initialRemainder < 0 ? initialRemainder + denominator : initialRemainder;
        const auto row = static_cast<int32_t>(edge.stepY / scanUnit);
        const int32_t rowFraction = row % denominator;
        rowQuotient = row / denominator - (rowFraction < 0);
        rowRemainder = rowFraction < 0 ? rowFraction + denominator : rowFraction;
    }

    void Advance()
    {
        quotient += rowQuotient;
        remainder += rowRemainder;
        if (remainder >= divisor) {
            remainder -= divisor;
            ++quotient;
        }
    }
};

template<class Vertex>
int64_t ScanEdgeAt(const Vertex& a, const Vertex& b, int64_t x, int64_t y)
{
    return (x - a.x) * (int64_t{b.y} - a.y) -
           (y - a.y) * (int64_t{b.x} - a.x);
}

template<class Vertex>
BspScanEdge MakeScanEdge(const Vertex& a, const Vertex& b, int sign, int x, int y)
{
    return {sign * ScanEdgeAt(a, b, x * scanUnit, y * scanUnit),
            sign * (int64_t{b.y} - a.y) * scanUnit,
            -sign * (int64_t{b.x} - a.x) * scanUnit};
}

template<class Polygon, class DrawSpan>
[[gnu::always_inline]] inline void ScanTriangleSpans(
    const Polygon& polygon, int width, int height, DrawSpan drawSpan,
    int firstRow = 0, int endRow = INT32_MAX)
{
    for (std::size_t triangle = 1; triangle + 1 < polygon.size(); ++triangle) {
        const auto& a = polygon[0];
        const auto& b = polygon[triangle];
        const auto& c = polygon[triangle + 1];
        const int minX = std::max(0, static_cast<int>(std::min({a.x, b.x, c.x}) >> 16));
        const int maxX = std::min(width - 1, static_cast<int>(std::max({a.x, b.x, c.x}) >> 16));
        const int minY = std::max(firstRow, static_cast<int>(std::min({a.y, b.y, c.y}) >> 16));
        const int maxY = std::min(std::min(height, endRow) - 1,
                                  static_cast<int>(std::max({a.y, b.y, c.y}) >> 16));
        const int64_t area = ScanEdgeAt(a, b, c.x, c.y);
        if (area == 0 || minX > maxX || minY > maxY) continue;

        const int sign = area < 0 ? -1 : 1;
        auto ab = MakeScanEdge(a, b, sign, minX, minY);
        auto bc = MakeScanEdge(b, c, sign, minX, minY);
        auto ca = MakeScanEdge(c, a, sign, minX, minY);
        for (int y = minY; y <= maxY; ++y) {
            int first = 0;
            int last = maxX - minX;
            const bool visible = bc.Intersect(first, last) &&
                ca.Intersect(first, last) && ab.Intersect(first, last);
            bc.atLeft += bc.stepY;
            ca.atLeft += ca.stepY;
            ab.atLeft += ab.stepY;
            if (visible) drawSpan(y, minX + first, minX + last);
        }
    }
}

struct BspConvexOutline {
    std::size_t top = 0, bottom = 0;
    int32_t left = 0, right = 0;
    int sign = 0;
};

template<class Polygon>
[[gnu::always_inline]] inline BspConvexOutline PrepareConvexOutline(const Polygon& polygon)
{
    const auto count = polygon.size();
    if (count < 4) return {};
    std::size_t top = 0;
    std::size_t bottom = 0;
    int32_t left = polygon[0].x;
    int32_t right = left;
    constexpr int64_t coordinateLimit = 8192 * scanUnit;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& p = polygon[i];
        // Reject extreme coordinates before evaluating products of deltas.
        if (p.x < -coordinateLimit || p.x > coordinateLimit ||
            p.y < -coordinateLimit || p.y > coordinateLimit) return {};
        if (p.y < polygon[top].y) top = i;
        if (p.y > polygon[bottom].y) bottom = i;
        left = std::min(left, p.x);
        right = std::max(right, p.x);
    }
    const int64_t area = ScanEdgeAt(polygon[0], polygon[1], polygon[2].x, polygon[2].y);
    if (area == 0) return {};
    const int sign = area < 0 ? -1 : 1;
    // Every nonadjacent vertex must be strictly on the interior side of
    // each edge. This also rejects duplicate, collinear and crossed edges.
    for (std::size_t i = 0; i < count; ++i) {
        const auto next = i + 1 == count ? 0 : i + 1;
        for (std::size_t j = 0; j < count; ++j) {
            if (j == i || j == next) continue;
            if (sign * ScanEdgeAt(polygon[i], polygon[next], polygon[j].x, polygon[j].y) <= 0) {
                return {};
            }
        }
    }
    return {top, bottom, left, right, sign};
}

// The two chains advance from the top vertex to the bottom vertex. At a
// horizontal edge, their two endpoints provide the inclusive row bounds.
template<bool Incremental = false, class Polygon, class DrawSpan>
[[gnu::always_inline]] inline bool ScanConvexSpans(
    const Polygon& polygon, int width, int height, DrawSpan drawSpan,
    int firstRow = 0, int endRow = INT32_MAX, const BspConvexOutline* prepared = nullptr)
{
    const auto count = polygon.size();
    const auto outline = prepared ? *prepared : PrepareConvexOutline(polygon);
    if (outline.sign == 0) return false;
    const int sign = outline.sign;
    const int minX = std::max(0, static_cast<int>(outline.left >> 16));
    const int maxX = std::min(width - 1, static_cast<int>(outline.right >> 16));
    const int minY = std::max(firstRow, static_cast<int>((polygon[outline.top].y + (1 << 16) - 1) >> 16));
    const int maxY = std::min(std::min(height, endRow) - 1, static_cast<int>(polygon[outline.bottom].y >> 16));
    if (minX > maxX || minY > maxY) return true;

    using Edge = std::conditional_t<Incremental, BspIncrementalEdge, BspScanEdge>;
    struct Chain {
        std::size_t vertex;
        int64_t lastY = INT64_MIN;
        Edge edge{};
    };
    Chain forward{outline.top};
    Chain backward{outline.top};
    auto advance = [&](Chain& chain, bool forwards, int y) {
        const int64_t row = y * scanUnit;
        while (chain.lastY < row) {
            const auto next = forwards
                ? (chain.vertex + 1 == count ? 0 : chain.vertex + 1)
                : (chain.vertex == 0 ? count - 1 : chain.vertex - 1);
            const auto& a = polygon[chain.vertex];
            const auto& b = polygon[next];
            chain.vertex = next;
            if (b.y <= a.y || b.y < row) continue;
            chain.lastY = b.y;
            const auto edge = forwards ? MakeScanEdge(a, b, sign, minX, y)
                                       : MakeScanEdge(b, a, sign, minX, y);
            if constexpr (Incremental) chain.edge = BspIncrementalEdge(edge);
            else chain.edge = edge;
        }
    };
    for (int y = minY; y <= maxY; ++y) {
        if constexpr (Incremental) {
            // The positive-X edge supplies the inclusive left bound:
            // ceil(-value / divisor) == -floor(value / divisor).
            const bool forwardIsLeft = sign > 0;
            advance(forward, forwardIsLeft, y);
            advance(backward, !forwardIsLeft, y);
            const int first = std::max(0, -forward.edge.quotient);
            const int last = std::min(maxX - minX, backward.edge.quotient);
            forward.edge.Advance();
            backward.edge.Advance();
            if (first <= last) drawSpan(y, minX + first, minX + last);
        } else {
            advance(forward, true, y);
            advance(backward, false, y);
            int first = 0;
            int last = maxX - minX;
            const bool visible = forward.edge.Intersect(first, last) &&
                backward.edge.Intersect(first, last);
            forward.edge.atLeft += forward.edge.stepY;
            backward.edge.atLeft += backward.edge.stepY;
            if (visible) drawSpan(y, minX + first, minX + last);
        }
    }
    return true;
}

} // namespace soft3d
