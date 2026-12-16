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
 *   Malte Grave - Fixed the destructor cleanup phase, explicit lifecycle state machine
 *******************************************************************************/

#pragma once

#include <atomic>
#include <cstdint>
#include <string_view>

#include "forte/arch/threadbase.h"
#include "forte/io/device/io_controller.h"
#include "forte/io/configFB/io_base.h"

namespace forte::io {

  /*! @brief Abstract controller configuration fb
   *
   * Base class of the controller configuration fb implementation.
   * All master or board IO configuration fb should inherit from this class or from its subclasses.
   *
   * Features:
   * - handles the basic events of a controller configuration fb (INIT, INITO with the corresponding data outputs
   * QI, QO, and STATUS)
   * - thread safe communication with the corresponding device controller (see #IODeviceController::getState)
   * - automatic error handling and restart of the Device Controller (see #IODeviceController)
   *
   * The fb holds one device controller for its whole lifetime. The derived fb owns it (usually as a member) and
   * passes it to the constructor. The fb starts the controller thread on INIT+ and on a restart, and ends it when
   * stopped, so the same controller runs several times (see IODeviceController).
   *
   * Lifecycle of the device controller:
   *
   *   Stopped --INIT+--> Starting --controller running--> Configuring --startup confirmed--> Running
   *   Starting/Configuring/Running --error (retries left)--> Restarting --stopped--> WaitingToRestart --timer-->
   * Starting Starting/Configuring/Running --INIT- or error (no retries left)--> Stopping --stopped--> Stopped
   *   Restarting --INIT---> Stopping
   *   WaitingToRestart --INIT---> Stopped
   *
   * Startup and stop may complete asynchronously, see #onStartup and #onStop. On deletion the controller is always
   * stopped synchronously. The time between two restarts grows with the number of errors in a row (1 s, 2 s, ...).
   * After #scmMaxErrors errors in a row the fb gives up and ends in Stopped. A failure of a running controller only
   * starts a new series of errors if the controller has run for at least #scmStableRunTime since its startup; a failure
   * right after the startup counts as another failed start. INIT+ and INIT- of the application reset the error counter.
   *
   * INIT+ in the other states:
   * - Starting, Configuring: ignored, the INITO of the running startup answers it
   * - Running: answered right away with the current QO and STATUS, the device controller keeps running
   * - Stopping, Restarting: carried out when the stop is done, the INITO of that startup answers it. A following INIT-
   *   cancels it.
   * - WaitingToRestart: the restart timer is cancelled and the device controller is started right away
   *
   * Stop and Start of the FB: the device controller keeps running while the FB is stopped. When only the FB was
   * stopped and its resource kept running, events for the FB were dropped. On Start the FB then wakes itself up and
   * catches up: it reacts on the current state of the device controller and on an expired restart timer. A startup or
   * stop waiting for the confirmation of attached FBs (see #onStartup and #onStop) cannot continue, as the
   * confirmation may have been dropped: a pending startup is handled as an error, a pending stop is completed
   * synchronously. Kill and Reset stop the device controller synchronously (see IOConfigFBBase).
   */
  class IOConfigFBController : public IOConfigFBBase {
    public:
      /*! @param paController Device controller of this fb. It is usually a member of the derived fb, which is
       * constructed after this base class: the constructor must therefore only store the reference.
       */
      IOConfigFBController(CFBContainer &paContainer,
                           const SFBInterfaceSpec &paInterfaceSpec,
                           const StringId paInstanceNameId,
                           IODeviceController &paController);
      ~IOConfigFBController() override;

      IODeviceController &getDeviceController() {
        return mController;
      }

      //! True from the start of the controller thread until it has been ended, attached fbs may use it in this time
      bool isDeviceControllerStarted() const {
        return mControllerStarted;
      }

    protected:
      enum class ConfigState {
        Stopped, //!< the device controller thread is not running
        Starting, //!< the device controller is initializing
        Configuring, //!< the device controller is running, the startup (#onStartup) is in progress
        Running, //!< the startup has finished, we are actively running
        Restarting, //!< stopping after an error, the device controller is started again when stopped
        WaitingToRestart, //!< stopped after an error, the restart timer is running, the controller thread is ended
        Stopping //!< stopping, the device controller is not started again
      };

      static const TEventID scmEventINITID = 0;
      static const TEventID scmEventINITOID = 0;
      static const TEventID scmEventINDID = 1;

      ConfigState getState() const {
        return mState;
      }

      void executeEvent(TEventID paEIID, CEventChainExecutionThread *const paECET) override;

      /*! @brief Sets the configuration of the Device Controller
       *
       * The method should create a local struct of the Device Controller Config and assign the corresponding global
       * data inputs to it. It should call the #IODeviceController::setConfig with a reference to the created config
       * struct.
       */
      virtual void setConfig() = 0;

      /*! @brief Called when the restart timer after an error has expired
       *
       * @param paECET event chain execution thread for sending any events
       */
      void restartTimerExpired(CEventChainExecutionThread *const paECET);

      /*! @brief Configures and starts the device controller
       *
       * It is called by the INIT+ event and when the restart timer after an error has expired.
       *
       * @param paECET event chain execution thread for sending any events
       * @return True if the device controller has been started
       */
      bool init(CEventChainExecutionThread *const paECET);

      /*! @brief Initializes an IO handle
       *
       * This method is used to forward handle descriptors to the device controller.
       * The #IODeviceController::addHandle method is called and in case the
       * #IODeviceController::HandleDescriptor::id is not empty, the handle is initialized with the
       * #IODeviceController::initHandle method.
       *
       * @param paHandleDescriptor Descriptor of the handle
       */
      void initHandle(IODeviceController::HandleDescriptor &paHandleDescriptor);

      /*! @brief Used for asynchronous initialization operations
       *
       * The method is called after the device controller has been initialized successfully.
       * It is, for example, used for the initialization of attached configuration fbs.
       *
       * This implementation confirms the startup right away. An override confirms it when its operations are done:
       * by calling IOConfigFBController::onStartup on success, or #startupFailed otherwise.
       *
       * @param paECET event chain execution thread for sending any events
       */
      virtual void onStartup(CEventChainExecutionThread *const paECET);

      /*! @brief Confirms a failed startup instead of IOConfigFBController::onStartup
       *
       * The fb sets QO to FALSE and STATUS to the error, the device controller keeps running.
       *
       * @param paECET event chain execution thread for sending any events
       * @param paError reason of the failure
       */
      void startupFailed(CEventChainExecutionThread *const paECET, std::string_view paError);

      /*! @brief Used for asynchronous stop operations (INIT- protocol for attached configuration fbs)
       *
       * The method is called when the device controller shall be stopped after an INIT- event or an error.
       * It is not called on deletion of the fb. Do not release any resources here.
       *
       * This implementation ends the device controller right away. An override confirms the stop by calling
       * IOConfigFBController::onStop when its operations are done.
       *
       * @param paECET event chain execution thread for sending any events
       */
      virtual void onStop(CEventChainExecutionThread *const paECET);

      /*! @brief Minimum run time in ticks after the startup for a failure to start a new series of errors
       *
       * A controller failing earlier has not really started (e.g., a bus which fails while it activates its slaves), so
       * the failure counts as another failed start.
       */
      static constexpr uint_fast64_t scmStableRunTime = 10 * static_cast<uint_fast64_t>(cgForteTicksPerSecond);

    private:
      //! Maximum value of #mErrorCounter. It sets the amount of retries after an error.
      static constexpr int scmMaxErrors = 5;

      //! Current state of the config FB, see #ConfigState
      ConfigState mState;

      //! Counter for received errors
      int mErrorCounter;

      //! Timer tick at which the restart timer expires
      uint_fast64_t mRestartDueTime;

      //! Timer tick at which the fb has reached Running, see #scmStableRunTime
      uint_fast64_t mRunningSince;

      //! An INIT+ arrived while stopping, it is carried out when the stop is done
      bool mInitPending;

      //! Device controller of this fb, owned by the derived fb
      IODeviceController &mController;

      //! True while the controller thread is started, see #isDeviceControllerStarted
      bool mControllerStarted;

      //! Set on Stop when the resource kept running, so events for this fb were dropped until the next Start
      bool mEventsDropped;

      //! Set on Start, the next external event catches up on the events dropped while the fb was stopped
      std::atomic<bool> mCatchUpPending;

      /*! @brief Finishes the startup, confirmed by #onStartup or #startupFailed
       *
       * @param paECET event chain execution thread for sending any events
       * @param paError reason if the startup failed, empty on success
       */
      void started(CEventChainExecutionThread *const paECET, std::string_view paError = {});

      /*! @brief Finishes the stop, confirmed by #onStop
       *
       * Ends the device controller thread and releases the resources of its run. Afterwards a pending INIT+ is carried
       * out, or, if the stop was caused by an error with retries left, the restart timer is started.
       *
       * @param paECET event chain execution thread for sending any events
       */
      void stopped(CEventChainExecutionThread *const paECET);

      void onError(CEventChainExecutionThread *const paECET, bool paIsFatal = true);

      //! Handles an INIT+ of the application in every state, see the class description
      void onInitPlus(CEventChainExecutionThread *const paECET);

      //! Handles an INIT- of the application in every state
      void onInitMinus(CEventChainExecutionThread *const paECET);

      //! Reacts on the current state of the device controller after it has woken up the fb
      void onControllerStateChanged(CEventChainExecutionThread *const paECET);

      /*! @brief Handles external events: wake-ups of the device controller, the expired restart timer, and the
       * catch-up after a Start (see #mCatchUpPending)
       *
       * @param paECET event chain execution thread for sending any events
       */
      void handleExternalEvent(CEventChainExecutionThread *const paECET);

      void onExecutionStarted() override;

      void onExecutionStopped() override;

      //! Registers the restart timer, the delay grows with #mErrorCounter
      void startRestartTimer(CEventChainExecutionThread *const paECET);

      /*! @brief Starts to stop the device controller via #onStop
       *
       * @param paECET event chain execution thread for sending any events
       * @param paTarget ConfigState::Restarting to start the device controller again when stopped,
       * ConfigState::Stopping otherwise
       */
      void requestStop(CEventChainExecutionThread *const paECET, ConfigState paTarget);

      void shutdownIO() final;

      /*! @brief Detaches all fbs which depend on this controller before it is stopped synchronously
       *
       * Called on deletion, Kill, and Reset, and when a stop waiting for attached fbs is completed after a Start.
       *
       * Implemented by controllers with attached configuration fbs (e.g., #IOConfigFBMultiMaster).
       */
      virtual void detachDependents() {
      }

      static constexpr std::string_view scmInitializing{"Waiting for initialization.."};
      static constexpr std::string_view scmFailedToInit{"Failed to initialize controller."};
      static constexpr std::string_view scmStartupInterrupted{"Startup interrupted by a stop of the FB."};
  };

} // namespace forte::io
