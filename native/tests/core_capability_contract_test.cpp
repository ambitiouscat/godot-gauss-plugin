#include <gdspatial/core/spatial_core_contract.h>

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {

class CheckContext final {
public:
    void expect(bool condition, std::string_view label) {
        ++checks_;
        if (!condition) {
            ++failures_;
            std::cerr << "FAIL: " << label << '\n';
        }
    }

    [[nodiscard]] int finish() const {
        if (failures_ != 0) {
            std::cerr << "[gdspatial-core-capability] FAIL (" << failures_ << "/"
                      << checks_ << " checks)\n";
            return EXIT_FAILURE;
        }
        std::cout << "[gdspatial-core-capability] PASS (" << checks_
                  << " checks; one internal Core contract)\n";
        return EXIT_SUCCESS;
    }

private:
    int checks_ = 0;
    int failures_ = 0;
};

} // namespace

int main() {
    const gdspatial::SpatialCoreContract& contract = gdspatial::spatial_core_contract();
    CheckContext check;
    check.expect(
        contract.capability_id == "gdspatial.spatial_streaming_core.internal.v1",
        "capability identity is manifest-derived");
    check.expect(
        contract.process_service_id == "gdspatial.core.process_services.internal.v1",
        "process service identity is manifest-derived");
    check.expect(contract.registration_instances == 1U, "Core registers exactly once");
    check.expect(contract.public_classdb_abi_frozen, "approved public ClassDB ABI remains frozen");
    check.expect(
        contract.http_implementation_allowed,
        "bounded HTTP implementation is authorized by the accepted threat model");
    check.expect(
        contract.tileset_profile_id == "core-tileset-profile-v1",
        "Core compiles the frozen tileset profile identity");
    check.expect(
        contract.tileset_asset_version == "1.1",
        "Core compiles the frozen 3D Tiles asset version");
    return check.finish();
}
