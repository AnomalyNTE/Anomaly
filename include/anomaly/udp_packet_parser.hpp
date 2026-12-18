#pragma once

#include <abc/udp_packet_parser.hpp>

namespace anomaly {
using abc::kUdpPacketMaximumVlanTags;
using abc::kUdpPacketMaximumIpv6ExtensionHeaders;
using abc::UdpPacketParseStatus;
using abc::UdpPacketIpVersion;
using abc::UdpPacketVlanTag;
using abc::UdpPacketMetadata;
using abc::UdpPacketParseResult;
using abc::ParseEthernetUdpPacket;
}
