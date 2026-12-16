/*******************************************************************************
 * Copyright (c) 2017 fortiss GmbH, Sichuan Qunyuan Technology Co., Ltd.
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
 *   Zijun Tang - add createSlaveHandler() hook and generic FB constructor
 *   Malte Grave - Attach to and detach from the master, cleanup on deletion
 *******************************************************************************/

#pragma once

#include <string_view>

#include "forte/io/configFB/io_base.h"
#include "forte/io/device/io_controller_multi.h"
#include "forte/io/configFB/io_adapter_multi.h"
#include "forte/io/configFB/io_master_multi.h"

namespace forte::io {

  /*! @brief Slave configuration fb attached to the bus adapter chain of an #IOConfigFBMultiMaster
   *
   * The slave owns no device controller. It uses the device controller of its master while it is attached, i.e., from
   * its successful lookup on INIT+ until INIT-, its deletion, or the deletion of the master.
   */
  class IOConfigFBMultiSlave : public IOConfigFBBase {
      friend class IOConfigFBMultiMaster;

    public:
      IOConfigFBMultiSlave(const TForteUInt8 *const paSlaveConfigurationIO,
                           const TForteUInt8 paSlaveConfigurationIONum,
                           int paType,
                           CFBContainer &paContainer,
                           const SFBInterfaceSpec &paInterfaceSpec,
                           const StringId paInstanceNameId);

      IOConfigFBMultiSlave(CFBContainer &paContainer,
                           const SFBInterfaceSpec &paInterfaceSpec,
                           forte::StringId paInstanceNameId,
                           const TForteUInt8 *const paSlaveConfigurationIO,
                           TForteUInt8 paSlaveConfigurationIONum,
                           int paType);

      ~IOConfigFBMultiSlave() override;

    protected:
      static const TEventID scmEventMAPID = 0;

      static const TEventID scmEventMAPOID = 0;
      static const TEventID scmEventINDID = 1;

      IOConfigFBMultiAdapter &BusAdapterOut() {
        return (*static_cast<IOConfigFBMultiAdapter *>(getPlugPinUnchecked(0)->getAdapterBlock()));
      }

      IOConfigFBMultiAdapter &BusAdapterIn() {
        return (*static_cast<IOConfigFBMultiAdapter *>(getSocketPinUnchecked(0)->getAdapterBlock()));
      }

      void executeEvent(TEventID paEIID, CEventChainExecutionThread *const paECET) override;

      IODeviceMultiController &getController() {
        // the master is constructed with an IODeviceMultiController
        return static_cast<IODeviceMultiController &>(mMaster->getDeviceController());
      }

      virtual const char *init() {
        return nullptr;
      }

      /*! @brief Removes everything the slave added to the device controller of its master (e.g., its device handler)
       *
       * Called while the slave is attached and the device controller of the master still exists.
       */
      virtual void deInit() {
        // do nothing
      }

      virtual void initHandles() = 0;

      virtual bool createSlaveHandler() {
        return true;
      }

      void initHandle(IODeviceController::HandleDescriptor &paHandleDescriptor);

      static constexpr std::string_view scmMasterNotFound{"Master not found"};

      size_t mIndex;

      const TForteUInt8 *mSlaveConfigurationIO;

    private:
      IOConfigFBMultiMaster *mMaster;

      int mType;

      bool mInitialized;

      TForteUInt8 mSlaveConfigurationIONum;
      bool *mSlaveConfigurationIOIsDefault;

      //! @return the reason if the initialization failed, empty on success
      std::string_view handleInitEvent();

      void attachToMaster(IOConfigFBMultiMaster &paMaster);

      /*! @brief Stops the slave and detaches it from its master
       *
       * Called on INIT-, on deletion of the slave, and on deletion of the master.
       */
      void detachFromMaster();

      void shutdownIO() final;

      static constexpr std::string_view scmMasterNotRunning{"Master not running"};
      static constexpr std::string_view scmNotFound{"Module not found"};
      static constexpr std::string_view scmIncorrectType{"Module type is incorrect"};
      static constexpr std::string_view scmCreateSlaveHandlerFailed{"Create slave handler failed"};
  };

} // namespace forte::io
