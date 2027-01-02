#pragma once

// The 24C02's and the X24C01's rules on the two-wire bus: the data line's level as the two
// sides drive it, and the device's moves on the edges of the lines a board presents. The chip is
// the array's size, 256 bytes the 24C02 and 128 the X24C01. The device's fields are the public
// struct's (neasant/mappers/bandai_fcg.h); nothing here holds state.

#include "neasant/mappers/bandai_fcg.h"

#include <cstdint>
#include <span>

namespace neasant::boards {

// The data line's level: low while the master pulls it low or the device drives a low, high only
// while both release it, the bus being open-drain with a pull-up (24C02C data sheet, 2.1).
// `masterReleased` is the board's drive, true when released.
[[nodiscard]] inline bool i2cDataLine(const I2cEeprom& device, bool masterReleased) noexcept {
  return masterReleased && device.output;
}

// The two lines as the board drives them after a write to its control register, `bytes` the
// device's array, 256 bytes on the 24C02 and 128 on the X24C01, whose size names the chip. The
// device reads the data line as i2cDataLine gives it, applies a change of the data line before a
// change of the clock when one write moves both, and moves on the edges: a fall of the data line
// while the clock is high is a start, a rise a stop; a rise of the clock clocks a bit in or
// samples the master's acknowledge; a fall of the clock places the next bit out, pulls the line
// low for an acknowledge or releases it after one.
inline void i2cPresent(I2cEeprom& device, bool scl, bool masterReleased,
                       std::span<std::uint8_t> bytes) noexcept {
  // "INES Mapper 159", the lead: "a 128-byte serial EEPROM (X24C01)"; "INES Mapper 016", the
  // lead: "no or 256 bytes of EEPROM".
  const bool x24c01 = bytes.size() == 128;

  // The data line first, read against the clock as the device last saw it (4.0: "Changes in the
  // data line while the clock line is high will be interpreted as a Start or Stop condition").
  const bool line = i2cDataLine(device, masterReleased);
  if (device.scl && line != device.sda) {
    if (!line) {
      // 4.2: "A high-to-low transition of the SDA line while the clock (SCL) is high determines a
      // Start condition"; in any stage, a repeated start included (8.2). On the X24C01 the byte
      // after it is the word address and the read/write bit (X24C01 data sheet, Start Condition;
      // Device Operation: "a seven bit word address and a R/W bit").
      device.stage = x24c01 ? I2cStage::AddressWithDirection : I2cStage::Control;
      device.bit = 0;
      device.shift = 0;
      device.output = true;
    } else {
      // 4.3: "A low-to-high transition of the SDA line while the clock (SCL) is high determines a
      // Stop condition". A byte in flight is dropped: every byte has landed at its acknowledge
      // (6.1).
      device.stage = I2cStage::Idle;
      device.bit = 0;
      device.output = true;
    }
  }

  // Then the clock's edge. In Idle every edge moves nothing (4.1, 4.2).
  if (scl != device.scl && device.stage != I2cStage::Idle) {
    const bool level = i2cDataLine(device, masterReleased);
    const bool receiving = device.stage == I2cStage::Control ||
                           device.stage == I2cStage::AddressWithDirection ||
                           device.stage == I2cStage::WordAddress ||
                           device.stage == I2cStage::DataIn;
    if (scl) {
      // A rise: a bit clocked in, "one bit of data per clock pulse" taken while the clock is high
      // (4.4), most significant first; or, after a byte sent, the master's acknowledge (4.5).
      if (receiving && device.bit < 8) {
        const unsigned next = static_cast<unsigned>(device.shift) << 1u | (level ? 1u : 0u);
        device.shift = static_cast<std::uint8_t>(next);
        ++device.bit;
        if (device.bit == 8) {
          switch (device.stage) {
            case I2cStage::Control:
              // 5.0: "Upon receiving a '1010' code and appropriate Chip Select bits, the slave
              // device outputs an Acknowledge signal"; the chip-select bits are not compared.
              if ((device.shift >> 4) != 0xAu) {
                device.stage = I2cStage::Idle;
                device.bit = 0;
                device.output = true;
              }
              break;
            case I2cStage::AddressWithDirection:
              // X24C01 data sheet, Acknowledge: "The X24C01 will respond with an acknowledge after
              // recognition of a start condition, a seven bit word address and a R/W bit"; the
              // address in bits 7-1, with no code to check (Figures 4 and 7).
              device.address = static_cast<std::uint8_t>(device.shift >> 1u);
              break;
            case I2cStage::WordAddress:
              // 6.1: "the word address … will be written into the Address Pointer".
              device.address = device.shift;
              break;
            default:
              // 6.1, 6.2: the data word written at the pointer, every address writable (WP tied
              // low, 6.3); "the four lower order Address Pointer bits are internally incremented
              // by one. The higher order four bits of the word address remains constant." On the
              // X24C01 a page is four bytes (X24C01 data sheet, Page Write: "the two low order
              // address bits are internally incremented by one. The high order five bits of the
              // address remain constant").
              bytes[device.address] = device.shift;
              if (x24c01) {
                device.address = static_cast<std::uint8_t>((device.address & 0x7Cu) |
                                                           ((device.address + 1u) & 0x03u));
              } else {
                device.address = static_cast<std::uint8_t>((device.address & 0xF0u) |
                                                           ((device.address + 1u) & 0x0Fu));
              }
              break;
          }
        }
      } else if (device.stage == I2cStage::DataOut && device.bit == 9 && level) {
        // 4.5: "A master must signal an end of data to the slave by not generating an
        // Acknowledge bit on the last byte that has been clocked out of the slave"; 8.1, 8.2:
        // the device "discontinues transmission".
        device.stage = I2cStage::Idle;
        device.bit = 0;
        device.output = true;
      }
    } else if (receiving) {
      // A fall after a byte received: the acknowledge pulled low through the ninth clock, then
      // released at its end with the next stage begun (4.5, Figure 4-2).
      if (device.bit == 8) {
        device.output = false;
        device.bit = 9;
      } else if (device.bit == 9) {
        device.output = true;
        device.bit = 0;
        switch (device.stage) {
          case I2cStage::Control:
          case I2cStage::AddressWithDirection:
            // On the X24C01 the read bit is the address byte's bit 0 and a read transmits from the
            // address just received (X24C01 data sheet, Byte Read: "The X24C01 responds with an
            // acknowledge and then transmits the eight bits of data"); its write bit is followed
            // by the data (Byte Write: "responds with an acknowledge, then waits for eight bits of
            // data").
            if ((device.shift & 0x01u) != 0) {
              // 5.0: the read/write bit set selects a read; 8.1: "the 24C02C issues an
              // acknowledge and transmits the eight bit data word", its first bit placed now.
              device.stage = I2cStage::DataOut;
              device.shift = bytes[device.address];
              device.output = (device.shift & 0x80u) != 0;
              device.bit = 1;
            } else {
              device.stage = device.stage == I2cStage::AddressWithDirection ? I2cStage::DataIn
                                                                            : I2cStage::WordAddress;
              device.shift = 0;
            }
            break;
          case I2cStage::WordAddress:
            device.stage = I2cStage::DataIn;
            device.shift = 0;
            break;
          default:
            // 6.2: up to 15 more data bytes follow; on the X24C01 up to three more (Page Write).
            device.shift = 0;
            break;
        }
      }
    } else {
      // A fall while transmitting (4.4, 8.1 to 8.3): the next bit placed, most significant first;
      // after the eighth the line released for the master's acknowledge and the pointer one more,
      // rolling over from $FF to $00 (8.1: "the address of the last word accessed, internally
      // incremented by one"; 8.3), and on the X24C01 from 127 to 0 (X24C01 data sheet, Sequential
      // Read: "At the end of the address space (address 127) the counter "rolls over" to zero");
      // after an acknowledge the next byte's first bit.
      if (device.bit < 8) {
        const auto place = static_cast<unsigned>(7 - device.bit);
        device.output = ((static_cast<unsigned>(device.shift) >> place) & 0x01u) != 0;
        ++device.bit;
      } else if (device.bit == 8) {
        device.output = true;
        const unsigned top = x24c01 ? 0x7Fu : 0xFFu;
        device.address = static_cast<std::uint8_t>((device.address + 1u) & top);
        device.bit = 9;
      } else {
        device.shift = bytes[device.address];
        device.output = (device.shift & 0x80u) != 0;
        device.bit = 1;
      }
    }
  }

  device.scl = scl;
  device.sda = i2cDataLine(device, masterReleased);
}

}  // namespace neasant::boards
