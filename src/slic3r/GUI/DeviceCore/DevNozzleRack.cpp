#include "DevNozzleRack.h"
#include "DevUtil.h"

#include <wx/event.h>
#include "slic3r/GUI/DeviceCore/DevNozzleSystem.h"
#include "slic3r/GUI/DeviceCore/DevFirmware.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

wxDEFINE_EVENT(DEV_RACK_EVENT_READING_FINISHED, wxCommandEvent);
namespace Slic3r
{

DevNozzleRack::DevNozzleRack(DevNozzleSystem* nozzle_system)
    : wxEvtHandler(), m_nozzle_system(nozzle_system)
{

}


void DevNozzleRack::Reset()
{
    m_position = RACK_POS_UNKNOWN;
    m_status = RACK_STATUS_UNKNOWN;
    m_cali_status = Rack_CALI_UNKNOWN;
    m_rack_type = RACK_TYPE_NONE;
    m_rack_cali_detail_bits = 0;
    m_rack_nozzles.clear();
}

// Orca does not have Studio's virtual tray list. Use the capacity of the reported rack.
int DevNozzleRack::GetRackSlotCount() const
{
    switch (m_rack_type) {
    case RACK_TYPE_A: return 9;
    case RACK_TYPE_B: return 7;
    case RACK_TYPE_NONE: return IsDirectConnectedRack() ? 7 : 6;
    default: return 6;
    }
}

bool DevNozzleRack::IsHotendDockingCalibrated(int addr_id) const
{
    if (addr_id < 0 || addr_id >= GetRackSlotCount()) {
        return false;
    }
    return DevUtil::get_flag_bits(m_rack_cali_detail_bits, 5 + addr_id, 1) == 1;
}

bool DevNozzleRack::HasHotendSlotDockingCalibrated() const
{
    const int slot_count = GetRackSlotCount();
    for (int addr_id = 0; addr_id < slot_count; ++addr_id) {
        if (IsHotendDockingCalibrated(addr_id)) {
            return true;
        }
    }
    return false;
}

void DevNozzleRack::SendReadingFinished()
{
   wxCommandEvent evt(DEV_RACK_EVENT_READING_FINISHED);
   evt.SetEventObject(this);
   wxPostEvent(this, evt);
}

bool DevNozzleRack::IsDirectConnectedRack() const
{
    // Type AB (0) is the H2C-style rack; direct-connected racks report a positive type.
    if (m_rack_type >= 0)
        return m_rack_type > 0;
    // Reports without "info2": recognise the P3C by model.
    const MachineObject* owner = m_nozzle_system ? m_nozzle_system->GetOwner() : nullptr;
    return owner && owner->printer_type == "N11";
}

DevNozzle DevNozzleRack::GetNozzle(int idx) const
{
    auto iter = m_rack_nozzles.find(idx);
    if (iter == m_rack_nozzles.end()) {
        DevNozzle nozzle;
        nozzle.SetOnRack(true);
        return nozzle;
    }

    return iter->second;
}

DevFirmwareVersionInfo DevNozzleRack::GetNozzleFirmwareInfo(int nozzle_id) const
{
    auto iter = m_rack_nozzles_firmware.find(nozzle_id);
    return iter != m_rack_nozzles_firmware.end() ? iter->second : DevFirmwareVersionInfo();
}


bool DevNozzleRack::HasUnreliableNozzles() const
{
    for (const auto& nozzle : m_rack_nozzles)
    {
        if (!nozzle.second.IsInfoReliable())
        {
            return true;
        }
    }
    return false;
}

bool DevNozzleRack::HasUnknownNozzles() const
{
    for (const auto& nozzle : m_rack_nozzles)
    {
        if (nozzle.second.IsUnknown())
        {
            return true;
        }
    }
    return false;
}

int DevNozzleRack::GetKnownNozzleCount() const
{
    int count = 0;
    for (const auto& nozzle : m_rack_nozzles)
    {
        if (!nozzle.second.IsEmpty() && !nozzle.second.IsUnknown())
        {
            count++;
        }
    }

    return count;
}

void DevNozzleRack::ParseRackInfo(const nlohmann::json& rack_info)
{
    ParseRackInfoV1_0(rack_info);
}

void DevNozzleRack::ParseRackInfoV1_0(const nlohmann::json& rack_info)
{
    DevJsonValParser::ParseVal(rack_info, "stat", m_status);
    if (m_status < RACK_STATUS_UNKNOWN || m_status >= RACK_STATUS_END)
    {
        m_status = RACK_STATUS_UNKNOWN; // Reset to default if out of range
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": Invalid rack status: " << m_status << ", reset";
    }

    DevJsonValParser::ParseVal(rack_info, "pos", m_position);
    if (m_position < RACK_POS_UNKNOWN || m_position >= RACK_POS_END)
    {
        m_position = RACK_POS_UNKNOWN; // Reset to default if out of range
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": Invalid rack position: " << m_position << ", reset";
    }

    DevJsonValParser::ParseVal(rack_info, "info", m_cali_status);

    // A partial report may contain only the legacy "info" field. Keep the last
    // explicit type and calibration bits until the connection resets.
    const auto info2 = rack_info.find("info2");
    if (info2 != rack_info.end() && info2->is_number_integer() && info2->get<int>() >= 0) {
        m_rack_cali_detail_bits = info2->get<int>();
        m_rack_type = static_cast<RackType>(DevUtil::get_flag_bits(m_rack_cali_detail_bits, 1, 4));
        m_cali_status = static_cast<RackCaliStatus>(DevUtil::get_flag_bits(m_rack_cali_detail_bits, 0, 1));
    }
}

};
