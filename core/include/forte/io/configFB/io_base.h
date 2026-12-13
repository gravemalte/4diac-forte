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

#include "forte/esfb.h"
#include "forte/datatypes/forte_bool.h"
#include "forte/datatypes/forte_wstring.h"

namespace forte::io {

  /*! @brief Common base of all IO configuration FBs
   *
   * Provides the common interface (QI, QO, STATUS) and the cleanup routine that every IO configuration FB runs when
   * it is deleted.
   *
   * Resource rules for derived FBs:
   * - Hardware and other resources needed while the device runs belong into the device controller
   *   (#IODeviceController): acquire them in its init() and release them in its deInit(). deInit() is always called
   *   once after init(), also if init() failed, on the controller thread.
   * - Resources that live as long as the FB belong into the FB: acquire them in the constructor or in initialize() and
   *   release them in #onDeinitialize.
   * - Never release resources in onStop() (only the INIT- protocol for attached FBs) or in the destructor.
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

    protected:
      CIEC_BOOL &QI() {
        return *static_cast<CIEC_BOOL *>(getDI(0));
      }

      CIEC_BOOL &QO() {
        return *static_cast<CIEC_BOOL *>(getDO(0));
      }

      CIEC_WSTRING &STATUS() {
        return *static_cast<CIEC_WSTRING *>(getDO(1));
      }

      /*! @brief Releases the resources that live as long as the FB
       *
       * Called once when the FB is deleted. All IO of the FB is already stopped and the device controller is deleted.
       */
      virtual void onDeinitialize() {
      }

      static const CIEC_WSTRING scmOK;
      static const CIEC_WSTRING scmStopped;

    private:
      /*! @brief Stops all IO of the FB synchronously
       *
       * Implemented by the IO configuration FB framework classes (controllers and slaves), not by device FBs.
       */
      virtual void shutdownIO() = 0;
  };

} // namespace forte::io
