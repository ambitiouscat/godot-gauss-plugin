#include "legacy_ldg_tileset_normalizer.h"

#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/core/error_macros.hpp>
#include <godot_cpp/variant/array.hpp>
#include <godot_cpp/variant/packed_float64_array.hpp>
#include <godot_cpp/variant/packed_string_array.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

using namespace godot;

namespace {

constexpr int64_t MAX_JSON_BYTES = 1024 * 1024;
constexpr int64_t MAX_NODES = 4096;
constexpr int64_t MAX_DEPTH = 64;
constexpr int64_t MAX_URI_BYTES = 2048;
constexpr double WGS84_A = 6378137.0;
constexpr double WGS84_F = 1.0 / 298.257223563;
constexpr double DEG_TO_RAD = 0.01745329251994329576923690768489;
constexpr const char *DG3_APPROVED_GCJ02_PROVIDER_ID = "fixture-oracle";
constexpr const char *DG3_APPROVED_GCJ02_PROVIDER_VERSION = "1";

struct ScanState {
    int64_t node_count = 0;
    int64_t uri_count = 0;
    int64_t replace_count = 0;
    int64_t max_depth = 0;
    Array uris;
    Array refinement_trace;
};

bool is_finite_number(const Variant &p_value) {
    if (p_value.get_type() != Variant::INT && p_value.get_type() != Variant::FLOAT) {
        return false;
    }
    return std::isfinite(static_cast<double>(p_value));
}

void add_error(Array &r_errors, const String &p_code) {
    if (!r_errors.has(p_code)) {
        r_errors.push_back(p_code);
    }
}

Variant snapshot_variant(const Variant &p_value) {
    if (p_value.get_type() == Variant::DICTIONARY) {
        return Dictionary(p_value).duplicate(true);
    }
    if (p_value.get_type() == Variant::ARRAY) {
        return Array(p_value).duplicate(true);
    }
    return p_value;
}

void add_rewrite(Array &r_provenance, const String &p_code, const String &p_path, const Variant &p_from, const Variant &p_to) {
    Dictionary entry;
    entry["code"] = p_code;
    entry["path"] = p_path;
    entry["from"] = snapshot_variant(p_from);
    entry["to"] = snapshot_variant(p_to);
    r_provenance.push_back(entry);
}

bool read_finite_array(const Variant &p_value, int64_t p_size, PackedFloat64Array &r_values) {
    if (p_value.get_type() == Variant::PACKED_FLOAT64_ARRAY) {
        const PackedFloat64Array values = p_value;
        if (values.size() != p_size) {
            return false;
        }
        for (int64_t index = 0; index < p_size; ++index) {
            if (!std::isfinite(values[index])) {
                return false;
            }
        }
        r_values = values;
        return true;
    }
    if (p_value.get_type() == Variant::ARRAY) {
        const Array values = p_value;
        if (values.size() != p_size) {
            return false;
        }
        r_values.resize(p_size);
        for (int64_t index = 0; index < p_size; ++index) {
            if (!is_finite_number(values[index])) {
                return false;
            }
            r_values.set(index, static_cast<double>(values[index]));
        }
        return true;
    }
    return false;
}

bool is_safe_ply_uri(const String &p_uri) {
    if (p_uri.is_empty() || p_uri.utf8().length() > MAX_URI_BYTES) {
        return false;
    }
    const String lowered = p_uri.to_lower();
    if (p_uri.begins_with("/") || p_uri.begins_with("\\") || p_uri.contains("\\") || p_uri.contains(":") ||
        lowered.contains("%2e") || lowered.contains("%2f") || lowered.contains("%5c") ||
        !lowered.ends_with(".ply")) {
        return false;
    }
    const PackedStringArray segments = p_uri.split("/", false);
    for (int64_t index = 0; index < segments.size(); ++index) {
        if (segments[index] == "." || segments[index] == "..") {
            return false;
        }
    }
    return !segments.is_empty();
}

bool validate_bounding_volume(const Variant &p_value) {
    if (p_value.get_type() != Variant::DICTIONARY) {
        return false;
    }
    const Dictionary volume = p_value;
    PackedFloat64Array values;
    if (volume.has("box")) {
        return read_finite_array(volume["box"], 12, values);
    }
    if (volume.has("sphere")) {
        return read_finite_array(volume["sphere"], 4, values) && values[3] >= 0.0;
    }
    if (volume.has("region")) {
        return read_finite_array(volume["region"], 6, values);
    }
    return false;
}

bool scan_node(const Dictionary &p_node, const String &p_path, int64_t p_depth, ScanState &r_state, Array &r_errors) {
    if (p_depth > MAX_DEPTH) {
        add_error(r_errors, "GDGS_LDG_LIMIT_DEPTH");
        return false;
    }
    if (r_state.node_count >= MAX_NODES) {
        add_error(r_errors, "GDGS_LDG_LIMIT_NODES");
        return false;
    }
    ++r_state.node_count;
    r_state.max_depth = std::max(r_state.max_depth, p_depth);

    if (!p_node.has("geometricError") || !is_finite_number(p_node["geometricError"]) || static_cast<double>(p_node["geometricError"]) < 0.0) {
        add_error(r_errors, "GDGS_LDG_INVALID_NODE_GEOMETRIC_ERROR");
    }
    if (!p_node.has("boundingVolume") || !validate_bounding_volume(p_node["boundingVolume"])) {
        add_error(r_errors, "GDGS_LDG_INVALID_BOUNDING_VOLUME");
    }
    if (p_node.has("transform")) {
        PackedFloat64Array transform;
        if (!read_finite_array(p_node["transform"], 16, transform)) {
            add_error(r_errors, "GDGS_LDG_INVALID_TRANSFORM");
        }
    }

    String refine;
    if (p_node.has("refine") && p_node["refine"].get_type() == Variant::STRING) {
        refine = String(p_node["refine"]).to_upper();
    } else {
        add_error(r_errors, "GDGS_LDG_INVALID_REFINE");
    }
    if (refine == "REPLACE") {
        ++r_state.replace_count;
    } else if (refine != "ADD" && refine != "NONE") {
        add_error(r_errors, "GDGS_LDG_INVALID_REFINE");
    }

    String uri;
    if (p_node.has("content")) {
        if (p_node["content"].get_type() != Variant::DICTIONARY) {
            add_error(r_errors, "GDGS_LDG_INVALID_CONTENT");
        } else {
            const Dictionary content = p_node["content"];
            if (!content.has("uri") || content["uri"].get_type() != Variant::STRING) {
                add_error(r_errors, "GDGS_LDG_INVALID_CONTENT_URI");
            } else {
                uri = content["uri"];
                if (!uri.is_empty()) {
                    if (uri.utf8().length() > MAX_URI_BYTES) {
                        add_error(r_errors, "GDGS_LDG_LIMIT_URI_BYTES");
                    } else if (!is_safe_ply_uri(uri)) {
                        add_error(r_errors, "GDGS_LDG_UNSAFE_CONTENT_URI");
                    } else {
                        ++r_state.uri_count;
                        r_state.uris.push_back(uri);
                    }
                }
            }
        }
    }
    if (refine == "NONE" && p_depth > 0) {
        add_error(r_errors, "GDGS_LDG_NON_ROOT_REFINE_NONE");
    } else if (refine == "NONE" && !uri.is_empty()) {
        add_error(r_errors, "GDGS_LDG_ROOT_NONE_WITH_CONTENT_UNSUPPORTED");
    }

    Dictionary trace;
    trace["path"] = p_path;
    trace["refine"] = refine;
    trace["content_uri"] = uri;
    r_state.refinement_trace.push_back(trace);

    if (p_node.has("children")) {
        if (p_node["children"].get_type() != Variant::ARRAY) {
            add_error(r_errors, "GDGS_LDG_INVALID_CHILDREN");
            return false;
        }
        const Array children = p_node["children"];
        for (int64_t index = 0; index < children.size(); ++index) {
            if (r_errors.has("GDGS_LDG_LIMIT_NODES")) {
                break;
            }
            if (children[index].get_type() != Variant::DICTIONARY) {
                add_error(r_errors, "GDGS_LDG_INVALID_CHILD");
                continue;
            }
            scan_node(children[index], p_path + String("/children/") + String::num_int64(index), p_depth + 1, r_state, r_errors);
        }
    }
    return r_errors.is_empty();
}

PackedFloat64Array multiply_column_major(const PackedFloat64Array &p_left, const PackedFloat64Array &p_right) {
    PackedFloat64Array result;
    result.resize(16);
    for (int64_t column = 0; column < 4; ++column) {
        for (int64_t row = 0; row < 4; ++row) {
            double value = 0.0;
            for (int64_t index = 0; index < 4; ++index) {
                value += p_left[index * 4 + row] * p_right[column * 4 + index];
            }
            result.set(column * 4 + row, value);
        }
    }
    return result;
}

void normalize_refinement(Dictionary &r_node, const String &p_path, bool p_is_root, Array &r_provenance) {
    String uri;
    if (r_node.has("content") && r_node["content"].get_type() == Variant::DICTIONARY) {
        const Dictionary content = r_node["content"];
        if (content.has("uri") && content["uri"].get_type() == Variant::STRING) {
            uri = content["uri"];
        }
        if (uri.is_empty()) {
            r_node.erase("content");
            add_rewrite(r_provenance, "GDGS_LDG_REMOVE_EMPTY_CONTENT", p_path + String("/content"), content, Variant());
        }
    }
    if (p_is_root && String(r_node.get("refine", "")).to_upper() == "NONE" && uri.is_empty()) {
        r_node["refine"] = "ADD";
        add_rewrite(r_provenance, "GDGS_LDG_MAP_CONTENTLESS_ROOT_NONE_TO_ADD", p_path + String("/refine"), "NONE", "ADD");
    }
    if (r_node.has("children") && r_node["children"].get_type() == Variant::ARRAY) {
        Array children = r_node["children"];
        for (int64_t index = 0; index < children.size(); ++index) {
            Dictionary child = children[index];
            normalize_refinement(child, p_path + String("/children/") + String::num_int64(index), false, r_provenance);
            children[index] = child;
        }
        r_node["children"] = children;
    }
}

PackedFloat64Array wgs84_to_ecef(double p_longitude_degrees, double p_latitude_degrees, double p_height) {
    const double longitude = p_longitude_degrees * DEG_TO_RAD;
    const double latitude = p_latitude_degrees * DEG_TO_RAD;
    const double sin_latitude = std::sin(latitude);
    const double cos_latitude = std::cos(latitude);
    const double sin_longitude = std::sin(longitude);
    const double cos_longitude = std::cos(longitude);
    const double eccentricity_squared = WGS84_F * (2.0 - WGS84_F);
    const double prime_vertical = WGS84_A / std::sqrt(1.0 - eccentricity_squared * sin_latitude * sin_latitude);

    PackedFloat64Array result;
    result.push_back((prime_vertical + p_height) * cos_latitude * cos_longitude);
    result.push_back((prime_vertical + p_height) * cos_latitude * sin_longitude);
    result.push_back((prime_vertical * (1.0 - eccentricity_squared) + p_height) * sin_latitude);
    return result;
}

bool is_valid_geodetic_center(const PackedFloat64Array &p_center) {
    return p_center.size() == 3 && p_center[0] >= -180.0 && p_center[0] <= 180.0 && p_center[1] >= -90.0 && p_center[1] <= 90.0;
}

double ecef_distance(const PackedFloat64Array &p_left, const PackedFloat64Array &p_right) {
    const double delta_x = p_left[0] - p_right[0];
    const double delta_y = p_left[1] - p_right[1];
    const double delta_z = p_left[2] - p_right[2];
    return std::sqrt(delta_x * delta_x + delta_y * delta_y + delta_z * delta_z);
}

Dictionary build_coordinate_evidence(const PackedFloat64Array &p_wgs84_center, const String &p_source, const Dictionary &p_provider) {
    const double longitude = p_wgs84_center[0] * DEG_TO_RAD;
    const double latitude = p_wgs84_center[1] * DEG_TO_RAD;
    const double sin_latitude = std::sin(latitude);
    const double cos_latitude = std::cos(latitude);
    const double sin_longitude = std::sin(longitude);
    const double cos_longitude = std::cos(longitude);
    const PackedFloat64Array origin = wgs84_to_ecef(p_wgs84_center[0], p_wgs84_center[1], p_wgs84_center[2]);
    const double east[3] = {-sin_longitude, cos_longitude, 0.0};
    const double north[3] = {-sin_latitude * cos_longitude, -sin_latitude * sin_longitude, cos_latitude};
    const double up[3] = {cos_latitude * cos_longitude, cos_latitude * sin_longitude, sin_latitude};

    PackedFloat64Array enu_to_ecef;
    const double enu_values[16] = {
        east[0], east[1], east[2], 0.0,
        north[0], north[1], north[2], 0.0,
        up[0], up[1], up[2], 0.0,
        origin[0], origin[1], origin[2], 1.0,
    };
    for (double value : enu_values) {
        enu_to_ecef.push_back(value);
    }

    const double east_translation = -(east[0] * origin[0] + east[1] * origin[1] + east[2] * origin[2]);
    const double up_translation = -(up[0] * origin[0] + up[1] * origin[1] + up[2] * origin[2]);
    const double north_translation = north[0] * origin[0] + north[1] * origin[1] + north[2] * origin[2];
    PackedFloat64Array ecef_to_godot;
    const double godot_values[16] = {
        east[0], up[0], -north[0], 0.0,
        east[1], up[1], -north[1], 0.0,
        east[2], up[2], -north[2], 0.0,
        east_translation, up_translation, north_translation, 1.0,
    };
    for (double value : godot_values) {
        ecef_to_godot.push_back(value);
    }

    PackedFloat64Array enu_to_godot;
    const double local_values[16] = {
        1.0, 0.0, 0.0, 0.0,
        0.0, 0.0, -1.0, 0.0,
        0.0, 1.0, 0.0, 0.0,
        0.0, 0.0, 0.0, 1.0,
    };
    for (double value : local_values) {
        enu_to_godot.push_back(value);
    }

    Dictionary evidence;
    evidence["source"] = p_source;
    evidence["wgs84_center"] = p_wgs84_center;
    evidence["ecef_origin_m"] = origin;
    evidence["enu_to_ecef_column_major"] = enu_to_ecef;
    evidence["ecef_to_godot_local_column_major"] = ecef_to_godot;
    evidence["enu_to_godot_local_column_major"] = enu_to_godot;
    evidence["godot_axes"] = "X=east,Y=up,Z=-north";
    evidence["handedness"] = "right";
    evidence["units"] = "meters";
    evidence["matrix_order"] = "column-major";
    if (!p_provider.is_empty()) {
        evidence["provider_id"] = p_provider.get("id", "");
        evidence["provider_version"] = p_provider.get("version", "");
        evidence["provider_tolerance_m"] = p_provider.get("tolerance_m", 0.0);
    }
    return evidence;
}

Dictionary make_result(const String &p_mode) {
    Dictionary result;
    result["ok"] = false;
    result["mode"] = p_mode;
    result["errors"] = Array();
    result["warnings"] = Array();
    result["provenance"] = Array();
    result["document"] = Dictionary();
    result["stats"] = Dictionary();
    result["coordinate"] = Dictionary();
    return result;
}

} // namespace

void LegacyLdgTilesetNormalizer::_bind_methods() {
    ClassDB::bind_method(
        D_METHOD("normalize_json", "json", "mode", "coordinate_source", "provider"),
        &LegacyLdgTilesetNormalizer::normalize_json,
        DEFVAL("compat"),
        DEFVAL("WGS84"),
        DEFVAL(Dictionary())
    );
    ClassDB::bind_method(
        D_METHOD("normalize_document", "document", "mode", "coordinate_source", "provider"),
        &LegacyLdgTilesetNormalizer::normalize_document,
        DEFVAL("compat"),
        DEFVAL("WGS84"),
        DEFVAL(Dictionary())
    );
}

Dictionary LegacyLdgTilesetNormalizer::normalize_json(
    const String &p_json,
    const String &p_mode,
    const String &p_coordinate_source,
    const Dictionary &p_provider
) const {
    Dictionary result = make_result(p_mode);
    Array errors = result["errors"];
    if (p_json.utf8().length() > MAX_JSON_BYTES) {
        add_error(errors, "GDGS_LDG_LIMIT_JSON_BYTES");
        result["errors"] = errors;
        return result;
    }
    Ref<JSON> parser;
    parser.instantiate();
    if (parser->parse(p_json) != OK || parser->get_data().get_type() != Variant::DICTIONARY) {
        add_error(errors, "GDGS_LDG_INVALID_JSON");
        result["errors"] = errors;
        return result;
    }
    return normalize_document(parser->get_data(), p_mode, p_coordinate_source, p_provider);
}

Dictionary LegacyLdgTilesetNormalizer::normalize_document(
    const Dictionary &p_document,
    const String &p_mode,
    const String &p_coordinate_source,
    const Dictionary &p_provider
) const {
    const String mode = p_mode.to_lower();
    Dictionary result = make_result(mode);
    Array errors = result["errors"];
    if (mode != "strict" && mode != "compat") {
        add_error(errors, "GDGS_LDG_INVALID_MODE");
        result["errors"] = errors;
        return result;
    }
    if (!p_document.has("root") || p_document["root"].get_type() != Variant::DICTIONARY) {
        add_error(errors, "GDGS_LDG_MISSING_ROOT");
        result["errors"] = errors;
        return result;
    }

    const Dictionary source_root = p_document["root"];
    if (mode == "strict") {
        if (!p_document.has("asset") || p_document["asset"].get_type() != Variant::DICTIONARY) {
            add_error(errors, "GDGS_LDG_STRICT_MISSING_ASSET");
        }
        if (!p_document.has("geometricError") || !is_finite_number(p_document["geometricError"])) {
            add_error(errors, "GDGS_LDG_STRICT_MISSING_GEOMETRIC_ERROR");
        }
        if (source_root.has("refine") && String(source_root["refine"]).to_upper() == "NONE") {
            add_error(errors, "GDGS_LDG_STRICT_INVALID_REFINE_NONE");
        }
        result["errors"] = errors;
        return result;
    }

    PackedFloat64Array wgs84_center;
    PackedFloat64Array gcj02_center;
    PackedFloat64Array bounds;
    if (!read_finite_array(source_root.get("enuCenterForWGS84", Variant()), 3, wgs84_center) || !is_valid_geodetic_center(wgs84_center)) {
        add_error(errors, "GDGS_LDG_INVALID_WGS84_CENTER");
    }
    if (!read_finite_array(source_root.get("enuCenterForGCJ02", Variant()), 3, gcj02_center) || !is_valid_geodetic_center(gcj02_center)) {
        add_error(errors, "GDGS_LDG_INVALID_GCJ02_CENTER");
    }
    if (!read_finite_array(source_root.get("bounds", Variant()), 6, bounds)) {
        add_error(errors, "GDGS_LDG_INVALID_BOUNDS");
    }

    ScanState scan;
    scan_node(source_root, "/root", 0, scan, errors);
    if (p_document.has("extras") && p_document["extras"].get_type() != Variant::DICTIONARY) {
        add_error(errors, "GDGS_LDG_INVALID_TOP_LEVEL_EXTRAS");
    }
    if (!errors.is_empty()) {
        result["errors"] = errors;
        return result;
    }

    const String coordinate_source = p_coordinate_source.to_upper();
    PackedFloat64Array selected_wgs84 = wgs84_center;
    Dictionary provider_evidence;
    if (coordinate_source == "GCJ02") {
        if (p_provider.is_empty()) {
            add_error(errors, "GDGS_LDG_GCJ02_PROVIDER_REQUIRED");
        } else if (!static_cast<bool>(p_provider.get("approved", false)) ||
                   String(p_provider.get("id", "")) != DG3_APPROVED_GCJ02_PROVIDER_ID ||
                   String(p_provider.get("version", "")) != DG3_APPROVED_GCJ02_PROVIDER_VERSION) {
            add_error(errors, "GDGS_LDG_GCJ02_PROVIDER_NOT_APPROVED");
        } else {
            PackedFloat64Array provider_input;
            PackedFloat64Array provider_output;
            const bool valid_input = read_finite_array(p_provider.get("gcj02_center", Variant()), 3, provider_input);
            const bool valid_output = read_finite_array(p_provider.get("wgs84_center", Variant()), 3, provider_output);
            const Variant tolerance_value = p_provider.get("tolerance_m", Variant());
            const bool valid_tolerance = is_finite_number(tolerance_value) && static_cast<double>(tolerance_value) >= 0.0 && static_cast<double>(tolerance_value) <= 100.0;
            if (!valid_input || !valid_output || !valid_tolerance || !is_valid_geodetic_center(provider_input) || !is_valid_geodetic_center(provider_output)) {
                add_error(errors, "GDGS_LDG_GCJ02_PROVIDER_RESULT_INVALID");
            } else {
                for (int64_t index = 0; index < 3; ++index) {
                    if (std::abs(provider_input[index] - gcj02_center[index]) > 1e-12) {
                        add_error(errors, "GDGS_LDG_GCJ02_PROVIDER_INPUT_MISMATCH");
                    }
                }
                const PackedFloat64Array expected_ecef = wgs84_to_ecef(wgs84_center[0], wgs84_center[1], wgs84_center[2]);
                const PackedFloat64Array provider_ecef = wgs84_to_ecef(provider_output[0], provider_output[1], provider_output[2]);
                if (ecef_distance(expected_ecef, provider_ecef) > static_cast<double>(tolerance_value)) {
                    add_error(errors, "GDGS_LDG_GCJ02_PROVIDER_OUTPUT_OUT_OF_TOLERANCE");
                }
                selected_wgs84 = provider_output;
                provider_evidence = p_provider.duplicate(true);
            }
        }
    } else if (coordinate_source != "WGS84") {
        add_error(errors, "GDGS_LDG_COORDINATE_SOURCE_UNSUPPORTED");
    }
    if (!errors.is_empty()) {
        result["errors"] = errors;
        return result;
    }

    Dictionary normalized = p_document.duplicate(true);
    Dictionary normalized_root = normalized["root"];
    Array provenance;

    const Variant prior_asset = normalized.get("asset", Variant());
    Dictionary asset = prior_asset.get_type() == Variant::DICTIONARY ? Dictionary(prior_asset).duplicate(true) : Dictionary();
    asset["version"] = "1.1";
    normalized["asset"] = asset;
    add_rewrite(provenance, prior_asset.get_type() == Variant::NIL ? "GDGS_LDG_ADD_ASSET" : "GDGS_LDG_NORMALIZE_ASSET", "/asset", prior_asset, asset);
    const Variant prior_geometric_error = normalized.get("geometricError", Variant());
    normalized["geometricError"] = normalized_root["geometricError"];
    add_rewrite(provenance, "GDGS_LDG_PROMOTE_GEOMETRIC_ERROR", "/geometricError", prior_geometric_error, normalized_root["geometricError"]);

    normalize_refinement(normalized_root, "/root", true, provenance);
    Dictionary legacy_metadata;
    legacy_metadata["enuCenterForWGS84"] = wgs84_center;
    legacy_metadata["enuCenterForGCJ02"] = gcj02_center;
    legacy_metadata["bounds"] = bounds;
    for (const StringName key : {StringName("enuCenterForWGS84"), StringName("enuCenterForGCJ02"), StringName("bounds")}) {
        normalized_root.erase(key);
    }
    add_rewrite(provenance, "GDGS_LDG_MOVE_PRIVATE_ROOT_METADATA", "/root", legacy_metadata, "/extras/gdgsLegacyLdg");

    Dictionary coordinate = build_coordinate_evidence(selected_wgs84, coordinate_source, provider_evidence);
    const Variant prior_transform = normalized_root.get("transform", Variant());
    PackedFloat64Array local_root_transform;
    if (!read_finite_array(prior_transform, 16, local_root_transform)) {
        local_root_transform.resize(16);
        local_root_transform.set(0, 1.0);
        local_root_transform.set(5, 1.0);
        local_root_transform.set(10, 1.0);
        local_root_transform.set(15, 1.0);
    }
    normalized_root["transform"] = multiply_column_major(coordinate["enu_to_ecef_column_major"], local_root_transform);
    add_rewrite(provenance, "GDGS_LDG_REPLACE_ROOT_TRANSFORM_WITH_ENU_TO_ECEF", "/root/transform", prior_transform, normalized_root["transform"]);

    Dictionary extras = normalized.get("extras", Dictionary());
    legacy_metadata["coordinate_source"] = coordinate_source;
    legacy_metadata["normalizer"] = "gdgs-legacy-ldg-v1";
    extras["gdgsLegacyLdg"] = legacy_metadata;
    normalized["extras"] = extras;
    normalized["root"] = normalized_root;

    ScanState normalized_scan;
    Array normalized_scan_errors;
    scan_node(normalized_root, "/root", 0, normalized_scan, normalized_scan_errors);
    if (!normalized_scan_errors.is_empty()) {
        add_error(errors, "GDGS_LDG_INTERNAL_NORMALIZATION_INVALID");
        result["errors"] = errors;
        return result;
    }

    Dictionary stats;
    stats["node_count"] = scan.node_count;
    stats["uri_count"] = scan.uri_count;
    stats["replace_count"] = scan.replace_count;
    stats["max_depth"] = scan.max_depth;
    stats["uris"] = scan.uris;
    stats["source_refinement_trace"] = scan.refinement_trace;
    stats["normalized_refinement_trace"] = normalized_scan.refinement_trace;

    result["ok"] = true;
    result["errors"] = errors;
    result["provenance"] = provenance;
    result["document"] = normalized;
    result["stats"] = stats;
    result["coordinate"] = coordinate;
    return result;
}
