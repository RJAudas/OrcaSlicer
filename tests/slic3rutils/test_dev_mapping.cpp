// Match the include environment that libslic3r_gui TUs get from pchheader.hpp: Windows.h with
// WIN32_LEAN_AND_MEAN/NOMINMAX must come first so rpcndr.h's `byte` is processed before <cstddef>
// makes std::byte a competing candidate (otherwise the Windows COM headers pulled in via
// DeviceManager.hpp error with an ambiguous `byte`). wx/timer.h must precede DeviceManager.hpp,
// which includes DeviceErrorDialog.hpp (uses wxTimerEvent) before its own wx/timer.h include.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <catch2/catch_test_macros.hpp>
#include <wx/colour.h>
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "libslic3r/ProjectTask.hpp"
#include <vector>
#include <catch2/catch_message.hpp>

#include <catch2/catch_all.hpp>

#include <wx/timer.h>

#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevMapping.h"
#include "slic3r/GUI/DeviceCore/DevFilaSystem.h"
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/GUI/DeviceCore/DevNozzleRack.h"
#include "slic3r/GUI/DeviceCore/DevMappingNozzle.h"

#include <nlohmann/json.hpp>
#include "slic3r/GUI/DeviceCore/DevFilaSwitch.h"
#include "slic3r/GUI/DeviceCore/DevUtil.h"
#include "slic3r/GUI/DeviceCore/DevConfig.h"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include "libslic3r/PrintConfig.hpp"
#include <boost/filesystem/path.hpp>
#include <fstream>
#include <memory>
#include <string>

using json = nlohmann::json;
using namespace Slic3r;

TEST_CASE("AMS tray placeholder state follows the latest status", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const json empty_slot = json::parse(R"({
        "ams": {
            "tray_exist_bits": "0",
            "ams": [ { "id": "0", "info": "00000001", "tray": [
                { "id": "0", "tray_slot_placeholder": "1", "tray_color": "00000000" }
            ] } ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(empty_slot, &obj, obj.GetFilaSystem().get(), false);

    DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray("0", "0");
    REQUIRE(tray != nullptr);
    REQUIRE(tray->is_slot_placeholder);

    const json loaded_slot = json::parse(R"({
        "ams": {
            "tray_exist_bits": "1",
            "ams": [ { "id": "0", "info": "00000001", "tray": [
                { "id": "0", "tray_color": "FF0000FF" }
            ] } ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(loaded_slot, &obj, obj.GetFilaSystem().get(), false);

    CHECK_FALSE(tray->is_slot_placeholder);
}

TEST_CASE("An AMS unit is shown under the name its status gives it", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    const json named = json::parse(R"({
        "ams": { "ams": [ { "id": "0", "info": "00000001", "display_name": "Qidi Box 1", "tray": [] } ] }
    })");
    DevFilaSystemParser::ParseV1_0(named, &obj, obj.GetFilaSystem().get(), false);

    DevAms* ams = obj.GetFilaSystem()->GetAmsById("0");
    REQUIRE(ams != nullptr);
    CHECK(ams->GetDisplayName().ToStdString() == "Qidi Box 1");

    // Without a name the unit falls back to its type: an AMS (info type 1) with id 0 is AMS-1
    const json unnamed = json::parse(R"({
        "ams": { "ams": [ { "id": "0", "info": "00000001", "tray": [] } ] }
    })");
    DevFilaSystemParser::ParseV1_0(unnamed, &obj, obj.GetFilaSystem().get(), false);

    CHECK(ams->GetDisplayName().ToStdString() == "AMS-1");
}

TEST_CASE("AMS-3P status preserves tray bits above 32", "[DevFilaSystem]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    const auto status = json::parse(R"({
        "ams": {
            "ams_exist_bits": "4000",
            "tray_exist_bits": "fe000000000",
            "tray_read_done_bits": "fe000000000",
            "tray_is_bbl_bits": "fe000000000",
            "tray_reading_bits": "80000000000",
            "ams": [ { "id": "33", "info": "140001007", "tray": [ { "id": "0" }, { "id": "6" } ] } ]
        }
    })");
    const auto system = obj.GetFilaSystem();
    DevFilaSystemParser::ParseV1_0(status, &obj, system.get(), false);

    auto* ams = system->GetAmsById("33");
    REQUIRE(ams != nullptr);
    CHECK(ams->IsExist());
    CHECK(ams->GetAmsType() == DevAmsType::ZMULTI_B);
    CHECK(ams->GetSlotCount() == 7);
    REQUIRE(ams->GetTray("6") != nullptr);
    CHECK(ams->GetTray("6")->is_exists);
    CHECK(ams->IsTrayBitSet(obj.tray_reading_bits, 6));
    CHECK_FALSE(ams->IsTrayBitSet(obj.tray_reading_bits, 0));
    CHECK(ams->IsTrayBitSet(obj.tray_read_done_bits, 0));
    CHECK(ams->IsTrayBitSet(obj.tray_is_bbl_bits, 0));
    const auto tray_indices = system->GetTrayIndexMap();
    CHECK(tray_indices.count(37) == 1);
    CHECK(tray_indices.count(43) == 1);
}

TEST_CASE("Switch-bound AMS trays map to the left extruder", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");

    // aux bit 29 = Filament Track Switch installed (DevFilaSwitch.cpp:69-77)
    obj.GetFilaSwitch()->ParseFilaSwitchInfo(json::parse(R"({"aux":"20000000"})"));
    REQUIRE(obj.GetFilaSwitch()->IsInstalled());

    // info bits: 0-3 type(1=AMS), 8-11 extruder(0xE=switch-bound), 24-27 bind_switch_in(0)
    // tray_exist_bits bit 0 marks AMS 0 / tray 0 present so the mapping result survives the
    // is_exists check in is_valid_mapping_result (DevFilaSystem.cpp:769).
    // tray_info_idx/tray_type are intentionally omitted: the tray parse resolves the display
    // filament type via MachineObject::setting_id_to_type(), which reads the GUI preset bundle
    // (wxGetApp().preset_bundle) — unavailable in this headless unit test. The tray filament
    // type (only needed for the type-match below) is set directly after the parse instead.
    json print_push = json::parse(R"({
        "ams": {
            "tray_exist_bits": "1",
            "ams": [ {
                "id": "0",
                "info": "00000E01",
                "tray": [ { "id": "0", "tray_color": "FF0000FF" } ]
            } ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(print_push, &obj, obj.GetFilaSystem().get(), false);

    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    REQUIRE(ams_list.count("0") == 1);
    REQUIRE(ams_list.at("0")->GetBindedExtruderSet().count(MAIN_EXTRUDER_ID) == 1);
    REQUIRE(ams_list.at("0")->GetBindedExtruderSet().count(DEPUTY_EXTRUDER_ID) == 1);

    DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray("0", "0");
    REQUIRE(tray != nullptr);
    tray->m_fila_type = "PLA";

    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "PLA";
    fila.color = "FF0000FF";

    std::vector<FilamentInfo> result;
    std::vector<bool> map_opt(4, false);       // MappingOption: LEFT_AMS,RIGHT_AMS,LEFT_EXT,RIGHT_EXT (DevMapping.h:13-19)
    map_opt[MappingOption::USE_LEFT_AMS] = true;

    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);

    // A switch-bound AMS feeds BOTH extruders, so a left-only mapping request
    // must still land the filament on the AMS tray.
    REQUIRE(result.size() == 1);
    CHECK(result[0].tray_id == 0);
    CHECK(result[0].ams_id == "0");
}

TEST_CASE("Without a switch the binding set equals the single bound extruder", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    REQUIRE_FALSE(obj.GetFilaSwitch()->IsInstalled());

    // AMS 0: info extruder nibble = MAIN (right). AMS 1: nibble = DEPUTY (left).
    // AMS 2: no "info" key at all (old X1/P1 firmware) -> must default to MAIN.
    // tray_exist_bits: bit ams_id*4+tray_id -> 0x111 marks tray 0 of each AMS.
    json print_push = json::parse(R"({
        "ams": {
            "tray_exist_bits": "111",
            "ams": [
                { "id": "0", "info": "00000001", "tray": [ { "id": "0", "tray_color": "FF0000FF" } ] },
                { "id": "1", "info": "00000101", "tray": [ { "id": "0", "tray_color": "00FF00FF" } ] },
                { "id": "2",                     "tray": [ { "id": "0", "tray_color": "0000FFFF" } ] }
            ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(print_push, &obj, obj.GetFilaSystem().get(), false);

    // The invariant that keeps the binding-set mapping filter behavior-preserving for
    // ordinary printers: GetBindedExtruderSet() == { GetExtruderId() }, info key or not.
    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    REQUIRE(ams_list.count("0") == 1);
    REQUIRE(ams_list.count("1") == 1);
    REQUIRE(ams_list.count("2") == 1);
    for (const char* id : {"0", "1", "2"}) {
        const auto& ams = ams_list.at(id);
        INFO("ams " << id);
        REQUIRE(ams->GetBindedExtruderSet().size() == 1);
        REQUIRE(ams->GetBindedExtruderSet().count(ams->GetExtruderId()) == 1);
    }
    REQUIRE(ams_list.at("0")->GetExtruderId() == MAIN_EXTRUDER_ID);
    REQUIRE(ams_list.at("1")->GetExtruderId() == DEPUTY_EXTRUDER_ID);
    REQUIRE(ams_list.at("2")->GetExtruderId() == MAIN_EXTRUDER_ID);

    for (const char* id : {"0", "1", "2"}) {
        DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray(id, "0");
        REQUIRE(tray != nullptr);
        tray->m_fila_type = "PLA";
    }

    // A left-only request must exclude the MAIN-bound AMSes: the red filament exactly
    // matches AMS 0's red tray, so landing anywhere but AMS 1 (or unmapped) means the
    // exclusion is broken.
    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "PLA";
    fila.color = "FF0000FF";

    std::vector<FilamentInfo> result;
    std::vector<bool> map_opt(4, false);
    map_opt[MappingOption::USE_LEFT_AMS] = true;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].ams_id != "0");
    CHECK(result[0].ams_id != "2");

    // The mirrored right-only request maps to the exact-match MAIN-bound AMS.
    result.clear();
    map_opt[MappingOption::USE_LEFT_AMS]  = false;
    map_opt[MappingOption::USE_RIGHT_AMS] = true;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].ams_id == "0");
}

TEST_CASE("Switch-bound AMS with an invalid track is excluded from mapping", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    obj.GetFilaSwitch()->ParseFilaSwitchInfo(json::parse(R"({"aux":"20000000"})"));
    REQUIRE(obj.GetFilaSwitch()->IsInstalled());

    // info bits 24-27 = 0xF: switch-bound (0xE) but the input track is not yet valid -
    // the transient while the device is still homing the switch. The AMS must survive
    // (display keeps working) with an EMPTY binding set that excludes it from mapping.
    json print_push = json::parse(R"({
        "ams": {
            "tray_exist_bits": "1",
            "ams": [ { "id": "0", "info": "0F000E01", "tray": [ { "id": "0", "tray_color": "FF0000FF" } ] } ]
        }
    })");
    DevFilaSystemParser::ParseV1_0(print_push, &obj, obj.GetFilaSystem().get(), false);

    const auto& ams_list = obj.GetFilaSystem()->GetAmsList();
    REQUIRE(ams_list.count("0") == 1);
    REQUIRE(ams_list.at("0")->GetBindedExtruderSet().empty());
    REQUIRE_FALSE(ams_list.at("0")->GetSwitcherPos().has_value());
    REQUIRE_FALSE(obj.GetFilaSwitch()->IsReady());

    DevAmsTray* tray = obj.GetFilaSystem()->GetAmsTray("0", "0");
    REQUIRE(tray != nullptr);
    tray->m_fila_type = "PLA";

    FilamentInfo fila;
    fila.id    = 0;
    fila.type  = "PLA";
    fila.color = "FF0000FF";

    std::vector<FilamentInfo> result;
    std::vector<bool> map_opt(4, false);
    map_opt[MappingOption::USE_LEFT_AMS]  = true;
    map_opt[MappingOption::USE_RIGHT_AMS] = true;
    DevMappingUtil::ams_filament_mapping(&obj, {fila}, result, map_opt, {}, false);
    REQUIRE(result.size() == 1);
    CHECK(result[0].tray_id == -1);

    // Without the switch, the same 0xE AMS is dropped from the list entirely.
    MachineObject obj_no_switch(nullptr, nullptr, "test", "test_dev", "127.0.0.1");
    REQUIRE_FALSE(obj_no_switch.GetFilaSwitch()->IsInstalled());
    DevFilaSystemParser::ParseV1_0(print_push, &obj_no_switch, obj_no_switch.GetFilaSystem().get(), false);
    REQUIRE(obj_no_switch.GetFilaSystem()->GetAmsList().count("0") == 0);
}

TEST_CASE("Tray colours decode with or without a leading hash", "[DevFilaSystem]")
{
    // The printer reports "RRGGBBAA"; the send dialog stores a picked slot's colour as "#RRGGBBAA".
    const wxColour red(0xE0, 0x30, 0x20, 0xFF);
    CHECK(DevAmsTray::decode_color("E03020FF") == red);
    CHECK(DevAmsTray::decode_color("#E03020FF") == red);
    CHECK(DevAmsTray::decode_color("#E03020") == wxColour(255, 255, 255, 255));
    CHECK(DevAmsTray::decode_color("") == wxColour(255, 255, 255, 255));
}

TEST_CASE("Only the P3C rack is direct-connected", "[DevNozzleRack]")
{
    // On a direct-connected rack each AMS slot feeds its own hotend, so the send dialog hides the
    // hotend picker and re-requests the nozzle mapping when a slot changes.
    MachineObject p3c(nullptr, nullptr, "test", "p3c", "127.0.0.1");
    p3c.printer_type = "N11";
    CHECK(p3c.GetNozzleSystem()->GetNozzleRack()->IsDirectConnectedRack());

    MachineObject h2c(nullptr, nullptr, "test", "h2c", "127.0.0.1");
    h2c.printer_type = "O1C2";
    CHECK_FALSE(h2c.GetNozzleSystem()->GetNozzleRack()->IsDirectConnectedRack());

    MachineObject unknown(nullptr, nullptr, "test", "unknown", "127.0.0.1");
    CHECK_FALSE(unknown.GetNozzleSystem()->GetNozzleRack()->IsDirectConnectedRack());
}

TEST_CASE("The reported rack type overrides the model fallback", "[DevNozzleRack]")
{
    MachineObject unknown(nullptr, nullptr, "test", "unknown", "127.0.0.1");
    auto rack = unknown.GetNozzleSystem()->GetNozzleRack();
    rack->ParseRackInfo({{"info2", 3}}); // type A (bits 1-4 = 1), calibration bit set
    CHECK(rack->IsDirectConnectedRack());
    rack->ParseRackInfo({{"stat", 0}}); // a report without info2 keeps the last type
    CHECK(rack->IsDirectConnectedRack());
    rack->Reset();
    CHECK_FALSE(rack->IsDirectConnectedRack());

    MachineObject p3c(nullptr, nullptr, "test", "p3c", "127.0.0.1");
    p3c.printer_type = "N11";
    p3c.GetNozzleSystem()->GetNozzleRack()->ParseRackInfo({{"info2", 1}}); // type AB
    CHECK_FALSE(p3c.GetNozzleSystem()->GetNozzleRack()->IsDirectConnectedRack());
}

TEST_CASE("Rack reports keep the last explicit type and docking state until reconnect", "[DevNozzleRack]")
{
    MachineObject obj(nullptr, nullptr, "test", "rack", "127.0.0.1");
    auto* system = obj.GetNozzleSystem();
    const auto rack = system->GetNozzleRack();
    rack->ParseRackInfo({{"stat", 11}, {"info2", 5 | (1 << 11)}});
    CHECK(rack->GetRackSlotCount() == 7);
    CHECK(rack->IsHotendDockingCalibrated(6));
    CHECK_FALSE(rack->IsHotendDockingCalibrated(7));
    CHECK_FALSE(rack->IsHotendDockingCalibrated(-1));
    rack->ParseRackInfo({{"info", 0}});
    CHECK(rack->IsDirectConnectedRack());
    CHECK(rack->GetStatus() > DevNozzleRack::RACK_STATUS_IDLE);
    CHECK(rack->HasHotendSlotDockingCalibrated());
    rack->ParseRackInfo({{"stat", 0}, {"info2", 5 | (1 << 12)}});
    CHECK_FALSE(rack->HasHotendSlotDockingCalibrated());
    CHECK(rack->GetStatus() == DevNozzleRack::RACK_STATUS_IDLE);
    rack->ParseRackInfo({{"info2", 2 | (1 << 13)}});
    CHECK(rack->GetRackSlotCount() == 9);
    CHECK(rack->HasHotendSlotDockingCalibrated());
    obj.reset();
    CHECK_FALSE(rack->IsDirectConnectedRack());
    CHECK_FALSE(rack->HasHotendSlotDockingCalibrated());
    CHECK(rack->GetStatus() == DevNozzleRack::RACK_STATUS_UNKNOWN);
}

TEST_CASE("A mounted hotend covers only its own empty rack position after cancellation", "[DevNozzleRack]")
{
    MachineObject obj(nullptr, nullptr, "test", "p3c", "127.0.0.1");
    obj.printer_type = "N11";
    auto* system = obj.GetNozzleSystem();
    system->SetSupportNozzleRack(true);
    const nlohmann::json mounted{{"id", 0}, {"addr_id", 2}, {"diameter", 0.4}, {"type", "HS01"}};
    const nlohmann::json parked{{"id", 22}, {"addr_id", 6}, {"diameter", 0.4}, {"type", "HS01"}};
    nlohmann::json report{{"holder", {{"stat", 0}, {"info2", 4 | (127 << 5)}}},
                          {"nozzle", {{"exist", 1 | (1 << 22)}, {"hc", 64}, {"info", {mounted, parked}}}}};
    DevNozzleSystemParser::ParseV2_0(report, system);
    REQUIRE(system->HasAvailableHotend());
    CHECK_FALSE(system->GetNozzleByPosId(18).IsNormal());
    CHECK(system->HasMappedHotend(18));
    CHECK(system->HasMappedHotend(22));
    CHECK_FALSE(system->HasMappedHotend(17));
    CHECK_FALSE(system->HasMappedHotend(23));
    CHECK_FALSE(system->HasMappedHotend(-1));
    CHECK_FALSE(system->HasMappedHotend(255));

    SECTION("a tool still connected to an empty holder is detached") {
        report["nozzle"]["exist"] = 1;
        DevNozzleSystemParser::ParseV2_0(report, system);
        CHECK(system->GetRackNozzle(6).IsToolLostInHolder());
        CHECK_FALSE(system->HasMappedHotend(22));
    }
    SECTION("neither a pen nor a missing tool can print") {
        report["nozzle"]["exist"] = 1;
        report["nozzle"]["hc"] = 0;
        report["nozzle"]["info"][0]["type"] = "CE01";
        DevNozzleSystemParser::ParseV2_0(report, system);
        CHECK_FALSE(system->GetRackNozzle(6).IsToolLostInHolder());
        CHECK_FALSE(system->HasAvailableHotend());
        CHECK_FALSE(system->HasMappedHotend(18));
    }
    SECTION("presence and connection changes can arrive without the tool inventory") {
        DevNozzleSystemParser::ParseV2_0({{"nozzle", {{"exist", 0}}}}, system);
        CHECK_FALSE(system->HasMappedHotend(18));
        CHECK_FALSE(system->HasMappedHotend(22));
        CHECK(system->GetRackNozzle(6).IsToolLostInHolder());
        DevNozzleSystemParser::ParseV2_0({{"nozzle", {{"hc", 0}}}}, system);
        CHECK_FALSE(system->GetRackNozzle(6).IsToolLostInHolder());
        DevNozzleSystemParser::ParseV2_0({{"nozzle", {{"exist", 1}}}}, system);
        CHECK(system->HasMappedHotend(18));
        CHECK_FALSE(system->HasMappedHotend(22));
    }
    SECTION("a partial status preserves the mounted tool until reset") {
        DevNozzleSystemParser::ParseV2_0({{"nozzle", {{"state", 0}}}}, system);
        CHECK(system->HasMappedHotend(18));
        obj.reset();
        CHECK_FALSE(system->HasMappedHotend(18));
        CHECK_FALSE(system->HasAvailableHotend());
    }
}

TEST_CASE("The P3C device definition permits printing without removable storage", "[DevNozzleRack]")
{
    const auto path = boost::filesystem::path(PROFILES_DIR).parent_path() / "printers" / "N11.json";
    std::ifstream file(path.string());
    REQUIRE(file.good());
    const auto device = json::parse(file).at("00.00.00.00");
    DevConfig config(nullptr);
    config.ParseConfig(device.at("print"));
    CHECK(config.SupportPrintWithoutSD());
    config.ParseConfig({{"support_print_without_sd", false}});
    CHECK_FALSE(config.SupportPrintWithoutSD());
}

TEST_CASE("An AMS 3P reassignment uses the latest slot and matching rack reply", "[DevMapping]")
{
    MachineObject obj(nullptr, nullptr, "test", "p3c", "127.0.0.1");
    obj.printer_type = "N11";
    DevNozzleMappingCtrl controller(&obj);
    GCodeProcessorResult result;
    const std::vector<MultiNozzleUtils::NozzleInfo> nozzles{{"0.4", nvtStandard, 0, 0}, {"0.4", nvtStandard, 0, 1}};
    auto group = MultiNozzleUtils::LayeredNozzleGroupResult::create(std::vector<int>{0, 1}, nozzles, {0, 1});
    REQUIRE(group.has_value());
    result.nozzle_group_result = std::make_shared<MultiNozzleUtils::LayeredNozzleGroupResult>(*group);
    result.filament_change_sequence = {1, 0, 1};
    std::vector<FilamentInfo> filaments(2);
    filaments[0].id = 1;
    filaments[1].id = 0;
    filaments[0].ams_id = filaments[1].ams_id = "33";
    filaments[0].slot_id = "0";
    const auto prepare = [&] { return controller.PrepareAutoNozzleMappingV0(result, filaments, 1, 0); };
    json previous;
    for (int slot = 0; slot < 7; ++slot) {
        filaments[1].slot_id = std::to_string(slot);
        const auto request = prepare().at("print");
        REQUIRE(request.at("ams_mapping").size() == 33);
        CHECK(request["ams_mapping"][1] == ((33 << 8) | slot));
        CHECK(request["ams_mapping"][2] == (33 << 8));
        CHECK(request["ams_mapping"][3] == 0xFFFF);
        CHECK(request["filament_seq"] == json::array({-1, 1, 0}));
        CHECK(request["fila_info"][0]["direction"] == 2);
        if (!previous.empty())
            controller.ParseAutoNozzleMapping(previous);
        REQUIRE_FALSE(controller.HasResult());
        previous = {{"command", "get_auto_nozzle_mapping"}, {"sequence_id", request.at("sequence_id")},
                    {"result", "success"}, {"mapping", {16 + slot, 16}}};
    }
    controller.ParseAutoNozzleMapping(previous);
    CHECK(controller.GetMappedNozzlePosStrByFilaId(0) == "R7");
    CHECK(controller.GetMappedNozzlePosStrByFilaId(1) == "R1");
    CHECK(controller.GetNozzleMappingJson() == json::array({22, 16}));
    const auto request = prepare().at("print");
    REQUIRE_FALSE(controller.HasResult());
    previous["sequence_id"] = request.at("sequence_id");
    previous["mapping"] = {16, "bad"};
    controller.ParseAutoNozzleMapping(previous);
    CHECK(controller.GetNozzleMappingMap().empty());
    filaments[0].id = 32;
    CHECK(prepare().empty());
}

TEST_CASE("A cleared nozzle mapping ignores late replies", "[DevMapping]")
{
    DevNozzleMappingCtrl controller(nullptr);
    controller.Clear();
    for (const auto* sequence : {"42", ""}) {
        controller.ParseAutoNozzleMapping({{"command", "get_auto_nozzle_mapping"}, {"sequence_id", sequence},
                                           {"result", "success"}, {"mapping", {18, 22}}});
        CHECK_FALSE(controller.HasResult());
        CHECK(controller.GetNozzleMappingMap().empty());
        CHECK(controller.GetNozzleMappingJson().empty());
    }
}
