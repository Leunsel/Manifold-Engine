#pragma once

#include "Core/Errors.h"
#include "Core/Paths.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace Manifold
{
    enum class TableScriptPolicy
    {
        Ask,
        Always,
        Never
    };

    enum class QuitPolicy
    {
        Ask,
        Disable,
        Leave
    };

    enum class ThemeFamily
    {
        Standard,
        Red,
        Green,
        Blue
    };

    enum class ThemeMode
    {
        Dark,
        Light,
        System
    };

    inline constexpr ThemeFamily kThemeFamilies[] = { ThemeFamily::Standard, ThemeFamily::Red, ThemeFamily::Green, ThemeFamily::Blue };

    const char* ThemeFamilyKey(ThemeFamily family);
    const char* ThemeModeKey(ThemeMode mode);

    struct ThemeSettings
    {
        ThemeFamily Family = ThemeFamily::Standard;
        ThemeMode Mode = ThemeMode::Dark;
        int Corners = 0;
        std::string Custom;      // file stem of the custom theme in the themes folder, empty for a preset
        std::string CustomName;  // its display name, read from the file
        // The custom theme's colours with variant prefixes (red-light.Accent) and its sizes; empty for a preset.
        std::map<std::string, std::array<float, 4>> Colors;
        std::map<std::string, float> Sizes;
        bool Dirty = false;      // not stored in the ini: the custom theme file still has to be written
    };

    struct Settings
    {
        int X = 0;
        int Y = 0;
        int Width = 1180;
        int Height = 760;
        bool Placed = false;
        bool Maximised = false;

        int UpdateIntervalMs = 250;
        int FreezeIntervalMs = 100;
        int ScanThreads = 0;
        bool FastScan = true;
        bool PauseWhileScanning = false;
        bool ScanPrivate = true;
        bool ScanImage = true;
        bool ScanMapped = false;
        bool ScanSkipNoCache = true;
        bool ScanSkipWriteCombine = true;
        int ScanMemoryMb = -1;  // RAM for scan results: -1 Auto, 0 disk only, else megabytes
        std::uint32_t AllTypes = 0x3F;
        int ResultValueRefreshMs = 500;
        int AddressColumn = 2;
        int AddressDigits = 0;

        bool AutorunEnabled = true;
        bool HoldNewModules = true;
        bool ScriptWindowsAppLook = true;
        bool ScriptEditorTabs = true;
        bool StructureTabs = true;
        bool StructureRtti = true;
        bool StructureNamedOnly = false;
        int ScriptCallbackLimitMs = 2000;
        bool LuaShowOnPrint = true;
        bool LuaWrapOutput = true;
        bool LegacyCodeEditor = false;
        bool LuaConsoleTime = true;
        bool LuaConsoleHex = false;
        bool LuaDocsPanel = false;
        bool AutoAssemblerLog = false;
        bool ScriptsStartEmpty = true;
        bool TemplateAskAddress = true;
        bool TemplateScriptInfo = true;
        bool TemplateInjectionInfo = true;
        int TemplateInjectionLines = 0;  // on each side of the injection point, 0: as many as the templates show by default
        bool TemplateInjectionSpaces = false;
        std::vector<std::string> AutoAttach;
        bool AutoAttachEnabled = false;
        TableScriptPolicy TableScripts = TableScriptPolicy::Ask;
        QuitPolicy ActiveScriptsOnQuit = QuitPolicy::Ask;
        int TableFileNames = 0;

        bool BackupsEnabled = true;
        int BackupIntervalMinutes = 5;
        int BackupVersions = 20;
        std::string BackupFolder;

        bool CompactMode = false;
        int ActiveWindowOpacity = 100;
        int InactiveWindowOpacity = 100;
        bool PlaySounds = true;
        bool TypeSubmenus = true;
        bool ReleaseMode = false;
        bool ProfilerEnabled = false;
        bool LayoutChecks = false;
        bool ProfilerInStatusBar = true;
        bool ShowSplash = true;
        bool CheckForUpdates = true;   // ask GitHub for a newer release at start
        std::string UpdateSeen;        // the version whose required notice was shown
        std::string UpdateSkipped;     // the version the user chose to skip
        int NopSledBest = 0;

        bool VerboseLog = false;
        bool LogDebugStrings = true;
        bool UseHardwareExecuteBreakpoints = false;
        bool UseInProcessDebugger = false;
        bool UseInProcessForHiddenThreads = false;
        bool ShowRegistersOnBreak = true;
        int BreakOnException = 0;
        std::string ExceptionRegionStart;
        std::string ExceptionRegionStop;
        bool StackFollowPointers = true;
        bool StackPointerTargets = false;
        bool StackCollapseZeros = true;
        int RegisterSections = 7;
        int VectorFormat = 0;
        bool RegisterEditing = true;
        int StackOffsets = 0;
        bool ShowSymbols = true;
        bool MemoryHexView = true;
        int MemoryCodeShare = 620;
        int DisassemblerRows = 0;
        bool AutoExplorer = true;

        int SignatureWildcard = 0;
        bool SignatureSpaces = true;
        int SignatureScope = 0;
        bool SignatureCodeOnly = false;
        bool SignatureMaskAddresses = true;
        int SignatureBranches = 2;
        int SignatureOffsets = 2;
        int SignatureImmediates = 1;
        std::string SignatureImmediateThreshold = "10000";
        int SignatureRegisters = 1;
        int SignatureMaxBytes = 128;
        int SignatureMinBytes = 8;
        bool SignatureStopAtFunctionEnd = false;
        bool SignatureOffset = false;
        int SignatureMaxOffset = 64;
        int SignatureMinSaving = 4;
        int SignatureCopyFormat = 0;
        std::string SignatureLabel = "INJECT";

        std::string PauseProcessKeys;
        std::string CodeFilterOutKeys = "F7";
        std::string CodeFilterKeepKeys = "F8";
        bool CodeFilterCalls = false;
        bool CodeFilterHotkeys = true;
        bool CrashWatch = true;
        bool BreakInScriptMemory = true;
        std::string PaletteRecent;  // the command palette's recent keys, newest first, joined by |

        std::vector<std::string> RecentTables;
        std::string LastProcess;
        ThemeSettings Theme;
        // Color.* and Size.* lines from before custom themes; written back until they are moved into theme files.
        std::map<std::string, std::array<float, 4>> LegacyThemeColors;
        std::map<std::string, float> LegacyThemeSizes;
        std::map<std::string, std::string> Shortcuts;
        // Rebased modules: module name -> "image" (its PE image base) or a hex base.
        std::map<std::string, std::string> Rebases;

        bool Load(const std::filesystem::path& path);
        Status Save(const std::filesystem::path& path) const;
        void AddRecentTable(const std::string& path);
    };

    struct SettingChoice
    {
        std::vector<const char*> Names;
        int (*Get)(const Settings&);
        void (*Set)(Settings&, int);
    };

    using SettingMember = std::variant<bool Settings::*, int Settings::*, std::uint32_t Settings::*, std::string Settings::*, std::vector<std::string> Settings::*, const SettingChoice*>;

    struct SettingField
    {
        const char* Section;
        const char* Key;
        SettingMember Member;
        int Min = std::numeric_limits<int>::min();
        int Max = std::numeric_limits<int>::max();
        bool OnlyWhenChanged = false;
    };

    std::span<const SettingField> SettingFields();
}
