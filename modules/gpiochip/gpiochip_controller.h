/*******************************************************************************
 * Copyright (c) 2023, 2025 OFFIS e.V.
 *
 * This program and the accompanying materials are made available under the
 * terms of the Eclipse Public License 2.0 which is available at
 * http://www.eclipse.org/legal/epl-2.0.
 *
 * SPDX-License-Identifier: EPL-2.0
 *
 * Contributors:
 *   Jörg Walter - initial implementation
 *   Malte Grave - one device controller per configuration fb
 *******************************************************************************/

#pragma once

#include <string_view>

#include "forte/io/device/io_controller.h"

namespace forte::eclipse4diac::io::gpiochip {

  class GPIOChipController : public forte::io::IODeviceController {
    public:
      GPIOChipController() = default;

      struct Config : IODeviceController::Config {
          unsigned int mChipNumber = 0;
          unsigned int mLineNumber = 0;
          enum ReadWriteMode { Input, PushPull, OpenDrain, OpenSource } mReadWriteMode = Input;
          enum BiasMode { None, PullUp, PullDown } mBiasMode = None;
          bool mActiveLow = false;
      };

      using IODeviceController::HandleDescriptor;

      void setConfig(struct IODeviceController::Config *paConfig) override {
        mConfig = *static_cast<Config *>(paConfig);
      }

      bool isHandleValueEqual(forte::io::IOHandle &) override {
        return false;
      }

      void handleChangeEvent(forte::io::IOHandle *paHandle) override;
      ::forte::io::IOHandle *createIOHandle(HandleDescriptor &paHandleDescriptor) override;

    protected:
      const char *init() override;
      void deInit() override;
      void runLoop() override;

    private:
      int mFd = -1;
      uint8_t mValue = 0;
      Config mConfig;

      static constexpr std::string_view scmFailedToAccessChip{"Failed to open GPIO chip device"};
      static constexpr std::string_view scmFailedToAcquireLine{"Failed to acquire GPIO line"};
      static constexpr std::string_view scmFailedToWatchLine{"Failed to monitor GPIO line for events"};
      static constexpr std::string_view scmFailedToWriteLine{"Failed to write GPIO line"};
      static constexpr std::string_view scmFailedToReadLine{"Failed to read GPIO line"};
  };

} // namespace forte::eclipse4diac::io::gpiochip
