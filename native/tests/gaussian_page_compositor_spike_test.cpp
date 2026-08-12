#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <queue>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

struct Check final {
    std::uint64_t total = 0;
    std::uint64_t passed = 0;

    void expect(bool condition, std::string_view message) {
        ++total;
        if (condition) {
            ++passed;
        } else {
            std::cerr << "FAIL: " << message << '\n';
        }
    }
};

struct Color final {
    double red = 0.0;
    double green = 0.0;
    double blue = 0.0;
    double alpha = 0.0;
};

struct Fragment final {
    std::size_t page = 0;
    std::size_t pixel = 0;
    std::size_t sequence = 0;
    double depth = 0.0;
    Color straight_color;
};

struct Fixture final {
    std::string name;
    std::size_t pixel_count = 0;
    std::vector<Fragment> fragments;
};

using Image = std::vector<Color>;

struct ErrorMetrics final {
    double rmse = 0.0;
    double maximum_absolute = 0.0;
};

struct PageDepthResult final {
    Image image;
    bool ambiguous_depth_intervals = false;
};

struct MergeResult final {
    bool accepted = false;
    Image image;
    std::size_t required_records = 0;
    std::size_t available_records = 0;
    std::size_t peak_queue_entries = 0;
    std::size_t workspace_bytes = 0;
    std::size_t comparisons = 0;
};

struct FixtureMetrics final {
    std::string name;
    ErrorMetrics page_depth;
    ErrorMetrics global_merge;
    ErrorMetrics weighted_oit;
    bool page_depth_ambiguous = false;
    std::size_t merge_workspace_bytes = 0;
    std::size_t merge_peak_queue_entries = 0;
    std::size_t merge_comparisons = 0;
};

constexpr double kExactTolerance = 1.0e-12;
constexpr std::size_t kMergeRecordBytes = 16;
constexpr std::size_t kMergeCursorBytes = 16;

void composite_front_to_back(Color& accumulated, const Color& straight) {
    const double alpha = std::clamp(straight.alpha, 0.0, 1.0);
    const double remaining = 1.0 - accumulated.alpha;
    accumulated.red += remaining * straight.red * alpha;
    accumulated.green += remaining * straight.green * alpha;
    accumulated.blue += remaining * straight.blue * alpha;
    accumulated.alpha += remaining * alpha;
}

[[nodiscard]] bool fragment_is_before(
    const Fragment& left,
    const Fragment& right) {
    if (left.depth != right.depth) {
        return left.depth < right.depth;
    }
    if (left.page != right.page) {
        return left.page < right.page;
    }
    return left.sequence < right.sequence;
}

[[nodiscard]] Image render_reference(const Fixture& fixture) {
    std::vector<std::vector<Fragment>> per_pixel(fixture.pixel_count);
    for (const Fragment& fragment : fixture.fragments) {
        if (fragment.pixel < fixture.pixel_count) {
            per_pixel[fragment.pixel].push_back(fragment);
        }
    }

    Image image(fixture.pixel_count);
    for (std::size_t pixel = 0; pixel < fixture.pixel_count; ++pixel) {
        auto& fragments = per_pixel[pixel];
        std::stable_sort(
            fragments.begin(),
            fragments.end(),
            fragment_is_before);
        for (const Fragment& fragment : fragments) {
            composite_front_to_back(image[pixel], fragment.straight_color);
        }
    }
    return image;
}

[[nodiscard]] PageDepthResult render_page_depth_ordered(
    const Fixture& fixture) {
    struct Page final {
        std::size_t id = 0;
        double minimum_depth = std::numeric_limits<double>::infinity();
        double maximum_depth = -std::numeric_limits<double>::infinity();
        std::vector<std::vector<Fragment>> per_pixel;
    };

    std::map<std::size_t, Page> pages;
    for (const Fragment& fragment : fixture.fragments) {
        auto [iterator, inserted] = pages.try_emplace(fragment.page);
        Page& page = iterator->second;
        if (inserted) {
            page.id = fragment.page;
            page.per_pixel.resize(fixture.pixel_count);
        }
        page.minimum_depth = std::min(page.minimum_depth, fragment.depth);
        page.maximum_depth = std::max(page.maximum_depth, fragment.depth);
        if (fragment.pixel < fixture.pixel_count) {
            page.per_pixel[fragment.pixel].push_back(fragment);
        }
    }

    std::vector<Page*> ordered_pages;
    ordered_pages.reserve(pages.size());
    for (auto& [id, page] : pages) {
        static_cast<void>(id);
        for (auto& fragments : page.per_pixel) {
            std::stable_sort(
                fragments.begin(),
                fragments.end(),
                fragment_is_before);
        }
        ordered_pages.push_back(&page);
    }
    std::stable_sort(
        ordered_pages.begin(),
        ordered_pages.end(),
        [](const Page* left, const Page* right) {
            const double left_center =
                0.5 * (left->minimum_depth + left->maximum_depth);
            const double right_center =
                0.5 * (right->minimum_depth + right->maximum_depth);
            if (left_center != right_center) {
                return left_center < right_center;
            }
            return left->id < right->id;
        });

    PageDepthResult result;
    result.image.resize(fixture.pixel_count);
    for (std::size_t page_index = 0; page_index < ordered_pages.size();
         ++page_index) {
        const Page& page = *ordered_pages[page_index];
        for (std::size_t other = page_index + 1;
             other < ordered_pages.size();
             ++other) {
            const Page& later = *ordered_pages[other];
            result.ambiguous_depth_intervals =
                result.ambiguous_depth_intervals ||
                (page.minimum_depth <= later.maximum_depth &&
                 later.minimum_depth <= page.maximum_depth);
        }
        for (std::size_t pixel = 0; pixel < fixture.pixel_count; ++pixel) {
            Color local;
            for (const Fragment& fragment : page.per_pixel[pixel]) {
                composite_front_to_back(local, fragment.straight_color);
            }
            Color local_as_straight = local;
            if (local.alpha > kExactTolerance) {
                local_as_straight.red /= local.alpha;
                local_as_straight.green /= local.alpha;
                local_as_straight.blue /= local.alpha;
            }
            composite_front_to_back(result.image[pixel], local_as_straight);
        }
    }
    return result;
}

[[nodiscard]] bool checked_multiply(
    std::size_t left,
    std::size_t right,
    std::size_t& product) {
    if (right != 0 && left > std::numeric_limits<std::size_t>::max() / right) {
        return false;
    }
    product = left * right;
    return true;
}

[[nodiscard]] bool checked_add(
    std::size_t left,
    std::size_t right,
    std::size_t& sum) {
    if (left > std::numeric_limits<std::size_t>::max() - right) {
        return false;
    }
    sum = left + right;
    return true;
}

[[nodiscard]] MergeResult render_bounded_global_merge(
    const Fixture& fixture,
    std::size_t record_capacity) {
    using PixelLists = std::vector<std::vector<Fragment>>;
    std::map<std::size_t, PixelLists> pages;
    for (const Fragment& fragment : fixture.fragments) {
        auto [iterator, inserted] = pages.try_emplace(fragment.page);
        if (inserted) {
            iterator->second.resize(fixture.pixel_count);
        }
        if (fragment.pixel < fixture.pixel_count) {
            iterator->second[fragment.pixel].push_back(fragment);
        }
    }
    for (auto& [page, per_pixel] : pages) {
        static_cast<void>(page);
        for (auto& fragments : per_pixel) {
            std::stable_sort(
                fragments.begin(),
                fragments.end(),
                fragment_is_before);
        }
    }

    MergeResult result;
    result.required_records = fixture.fragments.size();
    result.available_records = record_capacity;
    for (std::size_t pixel = 0; pixel < fixture.pixel_count; ++pixel) {
        std::size_t contributors = 0;
        for (const auto& [page, per_pixel] : pages) {
            static_cast<void>(page);
            if (!per_pixel[pixel].empty()) {
                ++contributors;
            }
        }
        result.peak_queue_entries =
            std::max(result.peak_queue_entries, contributors);
    }

    std::size_t records_bytes = 0;
    std::size_t cursors_bytes = 0;
    if (!checked_multiply(
            result.required_records,
            kMergeRecordBytes,
            records_bytes) ||
        !checked_multiply(
            result.peak_queue_entries,
            kMergeCursorBytes,
            cursors_bytes) ||
        !checked_add(records_bytes, cursors_bytes, result.workspace_bytes)) {
        return result;
    }
    if (result.required_records > record_capacity) {
        return result;
    }

    struct Cursor final {
        const std::vector<Fragment>* fragments = nullptr;
        std::size_t offset = 0;
    };
    struct CursorAfter final {
        std::size_t* comparisons = nullptr;

        [[nodiscard]] bool operator()(
            const Cursor& left,
            const Cursor& right) const {
            ++(*comparisons);
            const Fragment& left_fragment =
                (*left.fragments)[left.offset];
            const Fragment& right_fragment =
                (*right.fragments)[right.offset];
            return fragment_is_before(right_fragment, left_fragment);
        }
    };

    result.image.resize(fixture.pixel_count);
    for (std::size_t pixel = 0; pixel < fixture.pixel_count; ++pixel) {
        CursorAfter after{&result.comparisons};
        std::priority_queue<Cursor, std::vector<Cursor>, CursorAfter> queue(
            after);
        for (const auto& [page, per_pixel] : pages) {
            static_cast<void>(page);
            if (!per_pixel[pixel].empty()) {
                queue.push(Cursor{&per_pixel[pixel], 0});
            }
        }
        while (!queue.empty()) {
            Cursor cursor = queue.top();
            queue.pop();
            const Fragment& fragment = (*cursor.fragments)[cursor.offset];
            composite_front_to_back(
                result.image[pixel],
                fragment.straight_color);
            ++cursor.offset;
            if (cursor.offset < cursor.fragments->size()) {
                queue.push(cursor);
            }
        }
    }
    result.accepted = true;
    return result;
}

[[nodiscard]] Image render_weighted_oit(const Fixture& fixture) {
    struct Accumulation final {
        double red = 0.0;
        double green = 0.0;
        double blue = 0.0;
        double weighted_alpha = 0.0;
        double revealage = 1.0;
    };
    std::vector<Accumulation> accumulation(fixture.pixel_count);
    for (const Fragment& fragment : fixture.fragments) {
        if (fragment.pixel >= fixture.pixel_count) {
            continue;
        }
        const double alpha =
            std::clamp(fragment.straight_color.alpha, 0.0, 1.0);
        const double weight =
            std::clamp(alpha * 8.0 + 0.01, 0.01, 8.0);
        Accumulation& pixel = accumulation[fragment.pixel];
        pixel.red += fragment.straight_color.red * alpha * weight;
        pixel.green += fragment.straight_color.green * alpha * weight;
        pixel.blue += fragment.straight_color.blue * alpha * weight;
        pixel.weighted_alpha += alpha * weight;
        pixel.revealage *= 1.0 - alpha;
    }

    Image image(fixture.pixel_count);
    for (std::size_t pixel_index = 0; pixel_index < fixture.pixel_count;
         ++pixel_index) {
        const Accumulation& pixel = accumulation[pixel_index];
        const double alpha = 1.0 - pixel.revealage;
        if (pixel.weighted_alpha <= kExactTolerance) {
            continue;
        }
        image[pixel_index] = Color{
            (pixel.red / pixel.weighted_alpha) * alpha,
            (pixel.green / pixel.weighted_alpha) * alpha,
            (pixel.blue / pixel.weighted_alpha) * alpha,
            alpha,
        };
    }
    return image;
}

[[nodiscard]] ErrorMetrics compare_images(
    const Image& reference,
    const Image& candidate) {
    ErrorMetrics metrics;
    if (reference.size() != candidate.size() || reference.empty()) {
        metrics.rmse = std::numeric_limits<double>::infinity();
        metrics.maximum_absolute = std::numeric_limits<double>::infinity();
        return metrics;
    }
    double squared_error = 0.0;
    std::size_t component_count = 0;
    for (std::size_t index = 0; index < reference.size(); ++index) {
        const std::array<double, 4> expected{
            reference[index].red,
            reference[index].green,
            reference[index].blue,
            reference[index].alpha,
        };
        const std::array<double, 4> actual{
            candidate[index].red,
            candidate[index].green,
            candidate[index].blue,
            candidate[index].alpha,
        };
        for (std::size_t component = 0; component < expected.size();
             ++component) {
            const double difference = actual[component] - expected[component];
            squared_error += difference * difference;
            metrics.maximum_absolute =
                std::max(metrics.maximum_absolute, std::abs(difference));
            ++component_count;
        }
    }
    metrics.rmse = std::sqrt(squared_error / static_cast<double>(component_count));
    return metrics;
}

[[nodiscard]] Fixture make_disjoint_fixture() {
    return Fixture{
        "disjoint",
        2,
        {
            {0, 0, 0, 0.10, {1.0, 0.0, 0.0, 0.55}},
            {0, 0, 1, 0.20, {1.0, 0.8, 0.0, 0.25}},
            {1, 0, 2, 0.70, {0.0, 0.2, 1.0, 0.50}},
            {1, 0, 3, 0.80, {0.0, 1.0, 0.2, 0.20}},
            {0, 1, 4, 0.12, {1.0, 0.1, 0.1, 0.45}},
            {1, 1, 5, 0.74, {0.1, 0.1, 1.0, 0.65}},
        },
    };
}

[[nodiscard]] Fixture make_overlapping_fixture() {
    return Fixture{
        "overlapping",
        2,
        {
            {0, 0, 0, 0.10, {1.0, 0.0, 0.0, 0.55}},
            {0, 0, 1, 0.90, {0.0, 0.0, 1.0, 0.55}},
            {1, 0, 2, 0.40, {0.0, 1.0, 0.0, 0.55}},
            {1, 0, 3, 0.50, {1.0, 1.0, 0.0, 0.40}},
            {0, 1, 4, 0.12, {1.0, 0.2, 0.0, 0.60}},
            {0, 1, 5, 0.88, {0.0, 0.2, 1.0, 0.45}},
            {1, 1, 6, 0.42, {0.0, 1.0, 0.2, 0.50}},
            {1, 1, 7, 0.52, {1.0, 1.0, 0.2, 0.35}},
        },
    };
}

[[nodiscard]] Fixture make_interpenetrating_fixture() {
    return Fixture{
        "interpenetrating",
        2,
        {
            {0, 0, 0, 0.10, {1.0, 0.0, 0.0, 0.65}},
            {1, 0, 1, 0.75, {0.0, 0.0, 1.0, 0.65}},
            {0, 1, 2, 0.80, {1.0, 0.0, 0.0, 0.65}},
            {1, 1, 3, 0.12, {0.0, 0.0, 1.0, 0.65}},
        },
    };
}

void emit_metrics(const FixtureMetrics& metrics, bool trailing_comma) {
    std::cout << "{\"fixture\":\"" << metrics.name << "\",";
    std::cout << "\"page_depth\":{";
    std::cout << "\"ambiguous\":"
              << (metrics.page_depth_ambiguous ? "true" : "false") << ',';
    std::cout << "\"rmse\":" << metrics.page_depth.rmse << ',';
    std::cout << "\"max_abs\":" << metrics.page_depth.maximum_absolute
              << "},";
    std::cout << "\"bounded_global_merge\":{";
    std::cout << "\"rmse\":" << metrics.global_merge.rmse << ',';
    std::cout << "\"max_abs\":" << metrics.global_merge.maximum_absolute
              << ',';
    std::cout << "\"workspace_bytes\":" << metrics.merge_workspace_bytes
              << ',';
    std::cout << "\"peak_queue_entries\":"
              << metrics.merge_peak_queue_entries << ',';
    std::cout << "\"comparisons\":" << metrics.merge_comparisons << "},";
    std::cout << "\"weighted_oit\":{";
    std::cout << "\"rmse\":" << metrics.weighted_oit.rmse << ',';
    std::cout << "\"max_abs\":" << metrics.weighted_oit.maximum_absolute
              << "}}";
    if (trailing_comma) {
        std::cout << ',';
    }
}

} // namespace

int main() {
    Check check;
    const std::vector<Fixture> fixtures{
        make_disjoint_fixture(),
        make_overlapping_fixture(),
        make_interpenetrating_fixture(),
    };
    std::vector<FixtureMetrics> all_metrics;
    all_metrics.reserve(fixtures.size());

    for (const Fixture& fixture : fixtures) {
        const Image reference = render_reference(fixture);
        const PageDepthResult page_depth =
            render_page_depth_ordered(fixture);
        const MergeResult global_merge = render_bounded_global_merge(
            fixture,
            fixture.fragments.size());
        const Image weighted_oit = render_weighted_oit(fixture);
        Fixture reversed = fixture;
        std::reverse(reversed.fragments.begin(), reversed.fragments.end());
        const Image reversed_oit = render_weighted_oit(reversed);

        const ErrorMetrics page_depth_error =
            compare_images(reference, page_depth.image);
        const ErrorMetrics merge_error =
            compare_images(reference, global_merge.image);
        const ErrorMetrics oit_error =
            compare_images(reference, weighted_oit);
        const ErrorMetrics oit_permutation_error =
            compare_images(weighted_oit, reversed_oit);

        check.expect(global_merge.accepted, "Bounded global merge rejected a fitting fixture");
        check.expect(
            merge_error.maximum_absolute <= kExactTolerance,
            "Bounded global merge diverged from exact per-pixel depth order");
        check.expect(
            oit_permutation_error.maximum_absolute <= kExactTolerance,
            "Weighted OIT changed when page/fragment submission order reversed");
        check.expect(
            std::isfinite(oit_error.rmse),
            "Weighted OIT produced non-finite image error");

        if (fixture.name == "disjoint") {
            check.expect(
                !page_depth.ambiguous_depth_intervals,
                "Disjoint fixture was marked depth ambiguous");
            check.expect(
                page_depth_error.maximum_absolute <= kExactTolerance,
                "Page-depth ordering changed a disjoint fixture");
        } else {
            check.expect(
                page_depth.ambiguous_depth_intervals,
                "Overlapping fixture was not marked depth ambiguous");
            check.expect(
                page_depth_error.maximum_absolute > 0.01,
                "Page-depth ordering unexpectedly hid overlap error");
        }

        const MergeResult denied = render_bounded_global_merge(
            fixture,
            fixture.fragments.size() - 1);
        check.expect(
            !denied.accepted && denied.image.empty(),
            "Capacity denial published a partial global-merge image");
        check.expect(
            denied.required_records == fixture.fragments.size() &&
                denied.available_records + 1 == denied.required_records,
            "Capacity denial did not expose exact required/available records");

        all_metrics.push_back(FixtureMetrics{
            fixture.name,
            page_depth_error,
            merge_error,
            oit_error,
            page_depth.ambiguous_depth_intervals,
            global_merge.workspace_bytes,
            global_merge.peak_queue_entries,
            global_merge.comparisons,
        });
    }

    std::cout << std::setprecision(12);
    std::cout
        << "{\"schema\":\"gdspatial-gaussian-page-compositor-cpu-spike-v1\",";
    std::cout << "\"checks\":" << check.total << ',';
    std::cout << "\"passed\":" << check.passed << ',';
    std::cout << "\"blocking_readback_evidence\":false,";
    std::cout << "\"fixtures\":[";
    for (std::size_t index = 0; index < all_metrics.size(); ++index) {
        emit_metrics(all_metrics[index], index + 1 < all_metrics.size());
    }
    std::cout << "],";
    std::cout
        << "\"candidate\":\"bounded_global_merge_requires_gpu_spike\",";
    std::cout
        << "\"decision\":\"page-depth is exact only for disjoint intervals; weighted OIT is order-independent but approximate; bounded global merge is exact in the CPU oracle and fail-closed under capacity\"}"
        << '\n';
    return check.total == check.passed ? 0 : 1;
}
