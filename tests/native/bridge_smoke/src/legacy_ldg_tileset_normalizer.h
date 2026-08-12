#pragma once

#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/string.hpp>

namespace godot {

class LegacyLdgTilesetNormalizer : public RefCounted {
    GDCLASS(LegacyLdgTilesetNormalizer, RefCounted)

protected:
    static void _bind_methods();

public:
    Dictionary normalize_json(
        const String &p_json,
        const String &p_mode = "compat",
        const String &p_coordinate_source = "WGS84",
        const Dictionary &p_provider = Dictionary()
    ) const;
    Dictionary normalize_document(
        const Dictionary &p_document,
        const String &p_mode = "compat",
        const String &p_coordinate_source = "WGS84",
        const Dictionary &p_provider = Dictionary()
    ) const;
};

} // namespace godot
