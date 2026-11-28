#pragma once

#include "Monitor.h"

#include <windows.h>

#include <array>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

std::vector<unsigned> serialPorts();
std::wstring serialPortDetails(unsigned port);
std::string serialPortTarget(unsigned port);

class SerialError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

class Board
{
public:
    Board(unsigned port, bool resetOnOpen);
    ~Board();

    Board(const Board &) = delete;
    Board & operator=(const Board &) = delete;

    void writeRegister(uint16_t address, uint8_t value);
    void setMuted(bool muted);
    void setAttenuation(unsigned steps);
    void flush();
    void checkConnection();
    void reset();

private:
    void transfer(std::span<const uint8_t> spi);
    void transfer(std::initializer_list<uint8_t> spi);
    void queueRegister(uint16_t address, uint8_t value);
    bool isCarrier(unsigned bank, unsigned offset) const;
    uint8_t adjustedLevel(unsigned bank, unsigned offset) const;
    void refreshOperatorLevels();

    HANDLE port_ = INVALID_HANDLE_VALUE;
    std::string portName_;
    std::vector<OplRegisterWrite> registers_;
    std::array<uint8_t, 18> channelOutput_{};
    std::array<std::array<uint8_t, 0x16>, 2> operatorLevels_{};
    std::array<std::array<uint8_t, 0x16>, 2> sentLevels_{};
    unsigned attenuation_ = 0;
    uint8_t mode_ = 0;
    uint8_t fourOp_ = 0;
    uint8_t rhythm_ = 0;
    bool muted_ = false;
};
