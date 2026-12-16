/*******************************************************************************
 * Copyright (c) 2017 fortiss GmbH
 *
 * This program and the accompanying materials are made available under the
 * terms of the Eclipse Public License 2.0 which is available at
 * http://www.eclipse.org/legal/epl-2.0.
 *
 * SPDX-License-Identifier: EPL-2.0
 *
 * Contributors:
 *   Johannes Messmer - initial API and implementation and/or initial documentation
 *   Jose Cabral - Cleaning of namespaces
 *   Malte Grave - Common lifecycle and cleanup routine for all IO configuration FBs
 *******************************************************************************/

#pragma once

#include <string_view>

#include "forte/esfb.h"
#include "forte/datatypes/forte_bool.h"
#include "forte/datatypes/forte_string.h"

namespace forte::io {

  /*! @brief Common base of all IO configuration FBs
   *
   * Provides the common interface (QI, QO, STATUS) and the cleanup routine that every IO configuration FB runs when
   * it is deleted.
   *
   * Resource rules for derived FBs:
   * - Hardware and other resources needed while the device runs belong into the device controller
   *   (#IODeviceController): acquire them in its init() and release them in its deInit(). deInit() is always called
   *   once after init(), also if init() failed, after the controller thread has ended and the attached FBs have been
   *   stopped.
   * - Resources that live as long as the FB belong into the FB: acquire them in the constructor or in initialize() and
   *   release them in #onDeinitialize.
   * - Never release resources in onStop() (only the INIT- protocol for attached FBs) or in the destructor.
   *
   * Execution state changes of the FB:
   * - Stop: all IO keeps running and outputs hold their last values. Events for the stopped FB are not processed.
   * - Start: the FB continues where it was stopped (see #onExecutionStarted).
   * - Kill: all IO of the FB is stopped synchronously (#shutdownIO), as on deletion. After Reset and Start the FB can
   *   be initialized again.
   * - Reset: all IO still running after a Stop is stopped synchronously, then the initial values are set.
   */
  class IOConfigFBBase : public CEventSourceFB {
    public:
      IOConfigFBBase(CFBContainer &paContainer,
                     const SFBInterfaceSpec &paInterfaceSpec,
                     const StringId paInstanceNameId);
      ~IOConfigFBBase() override;

      /*! @brief Cleanup routine of all IO configuration FBs
       *
       * Stops all IO of this FB first (#shutdownIO), then lets the derived FB release its own resources
       * (#onDeinitialize) and finally deinitializes the function block.
       */
      void deinitialize() final;

      EMGMResponse changeExecutionState(EMGMCommandType paCommand) override;

      /*! @brief Starts a new event chain for this FB with its external event (cgExternalEventID)
       *
       * Used by device controllers to wake up their FBs, safe to call from any thread while the FB exists.
       */
      void startExternalEventChain();

    protected:
      CIEC_BOOL &QI() {
        return *static_cast<CIEC_BOOL *>(getDI(0));
      }

      CIEC_BOOL &QO() {
        return *static_cast<CIEC_BOOL *>(getDO(0));
      }

      CIEC_STRING &STATUS() {
        return *static_cast<CIEC_STRING *>(getDO(1));
      }

      //! Sets STATUS to the given text
      void setStatus(std::string_view paStatus) {
        STATUS() = CIEC_STRING(paStatus.data(), paStatus.size());
      }

      /*! @brief Releases the resources that live as long as the FB
       *
       * Called once when the FB is deleted. All IO of the FB is already stopped and the device controller is deleted.
       */
      virtual void onDeinitialize() {
      }

      /*! @brief Called after the FB has been stopped by a Stop command
       *
       * Implemented by the IO configuration FB framework classes, not by device FBs.
       */
      virtual void onExecutionStopped() {
      }

      /*! @brief Called after the FB has been started by a Start command
       *
       * Implemented by the IO configuration FB framework classes, not by device FBs.
       */
      virtual void onExecutionStarted() {
      }

      static constexpr std::string_view scmOK{"OK"};
      static constexpr std::string_view scmStopped{"Stopped"};

    private:
      /*! @brief Stops all IO of the FB synchronously
       *
       * Implemented by the IO configuration FB framework classes (controllers and slaves), not by device FBs.
       * Called on deletion, Kill, and Reset, so it must do nothing when the IO is already stopped.
       */
      virtual void shutdownIO() = 0;
  };

} // namespace forte::io
