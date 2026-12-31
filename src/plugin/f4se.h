#pragma once
// The few parts of F4SE 0.6.23's plugin interface that this plugin uses.
#include <cstddef>
#include <cstdint>

struct F4SEInterface {
    uint32_t f4seVersion, runtimeVersion, editorVersion, isEditor;
    void* (*QueryInterface)(uint32_t id);
    uint32_t (*GetPluginHandle)();
    uint32_t (*GetReleaseIndex)();
};

struct PluginInfo {
    uint32_t infoVersion;
    const char* name;
    uint32_t version;
};

struct F4SEMessage {
    const char* sender;
    uint32_t type, dataLen;
    void* data;
};

struct F4SEMessagingInterface {
    uint32_t interfaceVersion;
    bool (*RegisterListener)(uint32_t listener, const char* sender, void (*handler)(F4SEMessage*));
    bool (*Dispatch)(uint32_t sender, uint32_t type, void* data, uint32_t dataLen, const char* receiver);
    void* (*GetEventDispatcher)(uint32_t id);
};

struct F4SETaskInterface {
    uint32_t interfaceVersion;
    void (*AddTask)(void* task);        // runs on the game's main thread
    void (*AddUITask)(void* task);
};

struct F4SETrampolineInterface {
    uint32_t interfaceVersion;
    void* (*AllocateFromBranchPool)(uint32_t plugin, size_t size);      // code memory close to Fallout4.exe
    void* (*AllocateFromLocalPool)(uint32_t plugin, size_t size);
};

constexpr uint32_t kF4SEMessaging = 1, kF4SETask = 5, kF4SETrampoline = 7;
constexpr uint32_t kPreLoadGame = 2, kPostLoadGame = 3, kPreSaveGame = 4, kPostSaveGame = 5, kInputLoaded = 7, kGameLoaded = 9;
constexpr uint32_t kRuntime_1_10_163 = 0x010A0A30;
