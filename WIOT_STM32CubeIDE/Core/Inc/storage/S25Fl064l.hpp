/** @file S25Fl064l.hpp @brief Single-I/O 3.3-V S25FL064L driver with bounded asynchronous completion.
 * Port of Node/IoT_Node_Encrypted/src/storage/S25Fl064l.h on HAL SPI1 (PA4 CS#, PA5 SCK,
 * PA6 MISO, PA7 MOSI): identical opcodes, address checks, timeouts and fail-closed rules. */
#ifndef WIOT_S25FL064L_HPP
#define WIOT_S25FL064L_HPP
#include "storage/NorFlash.hpp"
namespace WiotStorage {
/** Dedicated SPI1 flash. Unknown JEDEC IDs and protected-write errors fail closed. */
class S25Fl064l final : public NorFlash {
public:
    explicit S25Fl064l(uint32_t expected) : expected_(expected) {}
    bool begin() override;
    bool read(uint32_t address,uint8_t* data,size_t size) override;
    bool program(uint32_t address,const uint8_t* data,size_t size) override;
    bool erase(uint32_t sectorAddress) override;
    Poll poll() override;
    uint32_t jedec() const override {return id_;}
    bool sleep() override;
    bool wake() override;
private:
    uint32_t expected_,id_=0,started_=0,timeout_=0;
    bool available_=false,asleep_=false,pending_=false,failed_=false;
    void select();
    void release();
    uint8_t transfer(uint8_t value);
    void command(uint8_t opcode);
    uint8_t status(uint8_t opcode);
    void address(uint8_t opcode,uint32_t value);
    bool writeEnabled();
};
}
#endif
