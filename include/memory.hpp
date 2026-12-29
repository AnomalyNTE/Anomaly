#pragma once

#include <abc/memory.hpp>
#include "pattern.hpp"

namespace ue5mem {
using abc::mem::ModuleInfo;
using abc::mem::SectionInfo;
using abc::mem::RegionInfo;
using abc::mem::EnumerateModules;
using abc::mem::FindModule;
using abc::mem::EnumerateSections;
using abc::mem::EnumerateRegions;
using abc::mem::EnumerateProcessRegions;
using abc::mem::ScanSection;
using abc::mem::ScanExecutableSections;
using abc::mem::ScanSectionBatch;
using abc::mem::ResolveRipRelative;
using abc::mem::ReadMemory;
using abc::mem::ReadMemoryInto;
using abc::mem::WriteMemory;
using abc::mem::PatchMemory;
using abc::mem::ProtectMemory;
using abc::mem::AllocateMemory;
using abc::mem::FreeMemory;
using abc::mem::ResolvePointerChain;
using abc::mem::ProtectionName;
using abc::mem::StateName;
using abc::mem::TypeName;
using abc::mem::Read;
using abc::mem::ReadAt;
using abc::mem::Write;
using abc::mem::Patch;
using abc::mem::ReadChainValue;
}
