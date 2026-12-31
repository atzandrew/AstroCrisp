# SPDX-License-Identifier: MIT
"""The part of the Wi-Fi driver that macOS sees is Malum's for the Raspberry Pi: the IO80211 and Skywalk classes, scans, joins and the WPA2
handshake. build.py makes copies in which astro_link.hpp stands for the chip."""

FROM = "../../cyw43455/"
OWN = ("astro_wlan.cpp", "astro_connac.cpp", "astro_consys.cpp", "astro_station.cpp", "astro_link.cpp")
CODE = ("wifi_native_boot.cpp", "wifi_native_registry.cpp", "wifi_native_wpa2.cpp", "wifi_native_sae.cpp", "wifi_native_sae_join.cpp", "wifi_native_join_worker.cpp",
        "wifi_native_scan_events.cpp", "wifi_native_skywalk.cpp", "wifi_native_skywalk_radio.cpp", "wifi_native_wcl_join.cpp",
        "wifi_native_wcl_kernel.cpp", "wifi_native_wcl_scan.cpp")
HEADERS = ("wifi_native_registry.hpp", "wifi_native_wpa2.hpp", "wifi_native_sae.hpp", "wifi_native_sae_join.hpp", "wifi_native_scan_worker.hpp", "wifi_native_skywalk.hpp",
           "wifi_native_wcl_join.hpp", "wifi_native_wcl_kernel.hpp", "wifi_native_wcl_scan.hpp", "wifi_native_channels.hpp", "wifi_io80211_26b131.hpp", "wifi_link_report.hpp",
           "wifi_tx_rings.hpp", "wifi_boot_firmware.hpp", "cyw43455_control.hpp", "cyw43455_scan.hpp", "cyw43455_station.hpp")
SOURCES = OWN + CODE

START = """bool start_native_station(bool is_d0, const MmioRegion &firmware, const FirmwareDescriptor &descriptor,
                          bool (*identify)(sdio::Bcm2712Host &, Backplane &, WlanCores &,
                                           bool) noexcept) noexcept"""

READ_CHANNELS = r"""[[gnu::cold, clang::minsize]] void read_firmware_channels(ControlLink &radio,
                                                          FirmwareScanChannels &channels) noexcept {
    uint8_t country[12];
    if (radio.iovar(kGetIovar, "country", country, sizeof(country)))
        (void)read_firmware_country({country, sizeof(country)}, channels.country);

    uint8_t data[1536]; // BRCMF_DCMD_MEDLEN for firmware chanspec lists.
    if (!parse_firmware_scan_channels(radio.read_chanspecs(data, sizeof(data)), channels)) {
        klog("[MALUM-WIFI-NATIVE] native firmware channel list unavailable\n");
        return;
    }
    unsigned kept = 0, active = 0, dfs = 0;
    for (unsigned index = 0; index < channels.count; ++index) {
        auto channel = channels.entries[index];
        uint32_t info = 0;
        if (!radio.read_channel_info(channel.chanspec, info)) {
            klog("[MALUM-WIFI-NATIVE] native per_chan_info failed chanspec=%04x\n", channel.chanspec);
            channels.count = 0;
            return;
        }
        channel.flags = firmware_scan_flags(channel.flags, info);
        if (!channel.flags) continue;
        channels.entries[kept++] = channel;
        active += (channel.flags & kChannelActive) != 0;
        dfs += (channel.flags & kChannelDfs) != 0;
    }
    channels.count = kept;
    klog("[MALUM-WIFI-NATIVE] native firmware channels count=%u active=%u dfs=%u country=%s\n", kept, active,
         dfs, channels.country);
}

"""

CHANGES = {
    "wifi_io80211_26b131.hpp": ( # no TKIP, no power saving
        ("destination[4] = 0x4eu;", "destination[4] = 0x0cu;", 1),
        ("    // Match verified CYW43455 WPA2-PSK/CCMP + 802.11n/ac + async SCAN_DONE capabilities on 26B131.\n    // byte 4: TKIP | AES | AES_CCM | PMGT (0x4e)\n",
         "    // byte 4: AES | AES_CCM (0x0c)\n", 1)),
    "wifi_native_registry.hpp": (
        ("    sdio::Dat1Interrupt *dat1;", "    RadioWake *dat1;", 1),
        (START + ";", "bool start_native_station(const uint8_t *address) noexcept; // the chip runs already", 1)),
    "wifi_native_registry.cpp": (
        ("MalumCYW43455", "AstroConnac", 2),
        ("Broadcom CYW43455 SDIO", "MediaTek MT6873 Wi-Fi", 1),
        ("Broadcom CYW43455 rev 6", "MediaTek MT6873 CONNAC", 1),
        ('"CYW43455', '"Connac', 3),
        # No number instead of a made-up one, and only the rates that we use so far
        ("    if (!active) return kIOReturnNotReady;\n    return write_rate_data(data, kRateDataBytes, mbps ? mbps : 72u)",
         "    if (!active || !mbps) return kIOReturnNotReady;\n    return write_rate_data(data, kRateDataBytes, mbps)", 1),
        ("        data[192] = 0xffu;\n", "", 1),
        ("            store_le16(data + 208, 0x0002u);\n", "            store_le16(data + 208, 0xffffu); // none\n", 1)),
    "wifi_native_boot.cpp": (
        ("using Identify = bool (*)(sdio::Bcm2712Host &, Backplane &, WlanCores &, bool) noexcept;\n", "", 1),
        ("""    // Kept for restarts: the staged firmware stays mapped for the whole boot.
    MmioRegion firmware;
    FirmwareDescriptor descriptor{};
    Identify identify{};
    bool is_d0{};
""", "", 1),
        ("    sdio::Bcm2712Host host;\n    Backplane bus{host};\n    ControlLink radio{bus};\n", "    ControlLink radio;\n", 1),
        ("sdio::Dat1Interrupt(station.host)", "RadioWake(station.radio)", 1),
        ("sdio::Dat1Interrupt", "RadioWake", 2),
        ("~Dat1Interrupt()", "~RadioWake()", 2),
        ("    station.host.begin_firmware_probe();\n", "", 2),
        ("station->host.begin_firmware_probe();\n", "\n", 2),
        ("            station->host.shutdown();\n", "", 1),
        ("""    auto &link = station.host.fast();
    const uint32_t in_use = (station.fast & ~(kFastDdr50 | kFastDma | kFastIrq)) |
                            (station.host.ddr50() ? kFastDdr50 : 0u) | (link.on(kFastDma) ? kFastDma : 0u) |
                            (station.endpoint.dat1 ? kFastIrq : 0u);
    publish_link_counters(station.counters, in_use);
""", "    publish_link_counters(station.counters, station.fast);\n", 1),
        ("""    WlanCores cores{};
    if (!station.host.initialize(station.is_d0) || !station.identify(station.host, station.bus, cores, true))
        return false;
    station.host.fast().allow(station.fast);
""", "", 1),
        ("""    if (!start_radio(station.host, station.bus, cores, station.firmware, station.descriptor, station.radio,
                     station.endpoint.address) ||
        !station.radio.prepare_station(""", "    if (!station.radio.prepare_station(", 1),
        ("    station.host.enable_dma();\n", "", 1),
        ("""    klog("[MALUM-WIFI-NATIVE] link: %s, %s (malum_wifi_fast=%u)\\n",
         station.host.ddr50() ? "DDR50" : "50 MHz high speed",
         station.host.fast().on(kFastDma) ? "DMA" : "PIO", station.fast);
""", "", 1),
        ("""        station.host.shutdown();
        station.radio.~ControlLink();
        station.bus.~Backplane();
        new (&station.bus) Backplane(station.host);
        new (&station.radio) ControlLink(station.bus);
        up = bring_up(station);
""", """        station.radio.~ControlLink();
        up = g_radio.restart();
        new (&station.radio) ControlLink();
        up = up && bring_up(station);
""", 1),
        (READ_CHANNELS, "", 1),
        ("(selected.chanspec & 0xc000u) == 0xc000u ? 433u : 72u;", "0; // not known", 1),
        ("read_firmware_channels(station.radio, updated)", "station.radio.read_channels(updated)", 1),
        ("read_firmware_channels(station->radio, station->endpoint.channels)", "station->radio.read_channels(station->endpoint.channels)", 1),
        (START, "bool start_native_station(const uint8_t *address) noexcept", 1),
        ("""    station->firmware = firmware;
    station->descriptor = descriptor;
    station->identify = identify;
    station->is_d0 = is_d0;
""", "    mem_copy(station->endpoint.address, address, sizeof(station->endpoint.address));\n", 1),
        ("station->fast = fast_options(given, fast);", "station->fast = given ? fast : kFastIrq | kFastBusy;", 1),
        ("    read_board_power(firmware, descriptor, station->endpoint.board_quarter_dbm);\n", "", 1)),
}

FILES = {FROM + name: (name, CHANGES.get(name, ())) for name in CODE + HEADERS}
FILES |= {f"../../bcm2712/{name}": (name, ()) for name in ("wifi_fast.hpp", "wifi_sdio_perf.hpp")}
