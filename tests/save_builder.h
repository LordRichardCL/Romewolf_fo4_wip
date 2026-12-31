#pragma once
// Writes made-up saves in the order the game does (BGSSaveLoadGame::SaveGame, 1.10.163), including its habit of
// leaving the table of contents blank until the end.
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

struct FakeRecord {
    uint32_t id;                // full form ID
    std::string data;
    uint8_t type = 0;
    uint32_t unpacked = 0;      // not 0: the game marks the data as compressed
    int width = -1;             // size of the length fields: 0, 1 or 2; -1 picks the smallest
};

struct FakeSave {
    std::string character = "Nora", location = "Sanctuary", gameVersion = "1.10.163.0";
    uint32_t number = 7, level = 12;
    int64_t savedAt = 1700000000;
    uint8_t formVersion = 68;
    uint32_t width = 8, height = 4;
    std::vector<std::string> full = { "Fallout4.esm", "DLCRobot.esm", "MyMod.esp" }, light = { "ccTest.esl", "Small.esl" };
    std::vector<FakeRecord> records = {
        { 0x00000014, "player" }, { 0x0001A2B3, std::string(300, 'x') }, { 0x02000800, "mymod" }, { 0x02000801, std::string(40, 'y'), 5, 90 },
        { 0xFE001801, "light" }, { 0xFF000A01, "created" }, { 0x01000F99, std::string(70000, 'z'), 1 },
    };
    std::vector<std::string> notes;
    uint32_t scriptBytes = 5000;

    // Where each part starts, for tests that damage one.
    struct { size_t table, globals1, globals2, records, globals3, formIDs, history; } at{};

    std::vector<uint8_t> Build()
    {
        out_.clear();
        Raw("FO4_SAVEGAME", 12);
        std::vector<uint8_t> whole;
        whole.swap(out_);
        U32(15); U32(number); Text(character); U32(level); Text(location); Text("1d.2h.3m"); Text("HumanRace");
        U16(1); U32(0); U32(0);
        const uint64_t time = 116444736000000000ull + static_cast<uint64_t>(savedAt) * 10000000ull;
        U32(static_cast<uint32_t>(time)); U32(static_cast<uint32_t>(time >> 32)); U32(width); U32(height);
        Sized(whole);
        out_.insert(out_.end(), static_cast<size_t>(width) * height * 4, 0x55);
        U8(formVersion);
        Text(gameVersion);

        whole.swap(out_);
        U8(static_cast<uint8_t>(full.size()));
        for (const auto& p : full) Text(p);
        if (formVersion >= 68) {
            U16(static_cast<uint16_t>(light.size()));
            for (const auto& p : light) Text(p);
        }
        Sized(whole);

        at.table = out_.size();
        out_.insert(out_.end(), 100, 0);
        at.globals1 = out_.size();
        for (uint32_t type : { 0u, 1u, 9u, 11u }) Block(type, 20 + type);
        at.globals2 = out_.size();
        for (uint32_t type : { 100u, 117u }) Block(type, 33);

        at.records = out_.size();
        ids_.clear();
        for (const FakeRecord& r : records) Record(r);
        at.globals3 = out_.size();
        Block(1000, 12);
        Block(1001, scriptBytes);
        at.formIDs = out_.size();
        U32(static_cast<uint32_t>(ids_.size()));
        for (uint32_t id : ids_) U32(id);
        U32(1);
        U32(0x0000003C);        // the Commonwealth
        at.history = out_.size();
        whole.swap(out_);
        out_.clear();
        U32(static_cast<uint32_t>(notes.size()));
        for (const auto& n : notes) Text(n);
        Sized(whole);

        const size_t end = out_.size();
        const uint32_t table[10] = { static_cast<uint32_t>(at.formIDs), static_cast<uint32_t>(at.history), static_cast<uint32_t>(at.globals1),
                                     static_cast<uint32_t>(at.globals2), static_cast<uint32_t>(at.records), static_cast<uint32_t>(at.globals3),
                                     4, 2, 2, static_cast<uint32_t>(records.size()) };
        std::memcpy(out_.data() + at.table, table, sizeof table);
        out_.resize(end);
        return out_;
    }

private:
    void Raw(const void* p, size_t n) { out_.insert(out_.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n); }
    void U8(uint8_t v) { Raw(&v, 1); }
    void U16(uint16_t v) { Raw(&v, 2); }
    void U32(uint32_t v) { Raw(&v, 4); }
    void Text(const std::string& s) { U16(static_cast<uint16_t>(s.size())); Raw(s.data(), s.size()); }
    void Block(uint32_t type, uint32_t size) { U32(type); U32(size); out_.insert(out_.end(), size, 0xAB); }

    // out_ holds one block; put its size before it and add both to `whole`.
    void Sized(std::vector<uint8_t>& whole)
    {
        std::vector<uint8_t> block;
        block.swap(out_);
        out_.swap(whole);
        U32(static_cast<uint32_t>(block.size()));
        Raw(block.data(), block.size());
        whole.clear();
    }

    void Record(const FakeRecord& r)
    {
        uint32_t packed;
        const uint32_t top = r.id >> 24;
        if (r.id == 0 || (top != 0 && top != 0xFF)) {
            size_t i = 0;
            while (i < ids_.size() && ids_[i] != r.id) ++i;
            if (i == ids_.size()) ids_.push_back(r.id);
            packed = static_cast<uint32_t>(i) + 1;          // counted from 1
        } else {
            packed = (top ? 0x800000 : 0x400000) | (r.id & 0x3FFFFF);
        }
        U8(static_cast<uint8_t>(packed >> 16)); U8(static_cast<uint8_t>(packed >> 8)); U8(static_cast<uint8_t>(packed));
        U32(0x80000001);
        const uint32_t size = static_cast<uint32_t>(r.data.size()), larger = size > r.unpacked ? size : r.unpacked;
        const int lengths = r.width >= 0 ? r.width : larger <= 0xFF ? 0 : larger <= 0xFFFF ? 1 : 2;
        U8(static_cast<uint8_t>(lengths << 6 | r.type));
        U8(formVersion);
        for (uint32_t v : { size, r.unpacked }) {
            if (lengths == 0) U8(static_cast<uint8_t>(v));
            else if (lengths == 1) U16(static_cast<uint16_t>(v));
            else U32(v);
        }
        Raw(r.data.data(), r.data.size());
    }

    std::vector<uint8_t> out_;
    std::vector<uint32_t> ids_;
};
