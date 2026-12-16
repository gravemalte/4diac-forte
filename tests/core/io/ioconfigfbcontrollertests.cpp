/*******************************************************************************
 * Copyright (c) 2026 Malte Grave, MSR Software GmbH
 *
 * This program and the accompanying materials are made available under the
 * terms of the Eclipse Public License 2.0 which is available at
 * http://www.eclipse.org/legal/epl-2.0.
 *
 * SPDX-License-Identifier: EPL-2.0
 *
 * Contributors:
 *   Malte Grave - initial API and implementation
 *   Tim Grocki - added tests for notification handling when the controller stops
 *******************************************************************************/

#include <boost/test/unit_test.hpp>

#include <atomic>
#include <cstdint>
#include <string>

#include "forte/funcbloc.h"
#include "forte/timerha.h"
#include "forte/datatypes/forte_bool.h"
#include "forte/datatypes/forte_wstring.h"
#include "forte/io/configFB/io_configFB_controller.h"
#include "forte/io/device/io_controller.h"

#include "../fbtests/fbtesterglobalfixture.h"
#include "../../../core/src/typelib_internal.h"

using namespace forte::literals;

/* Tests for IOConfigFBController.
 *
 * Shutdown: stopping the device controller writes STATUS(), which goes through a pure virtual method getDO().
 * We have a new design requirement that all cleanup happens in deinitialize(), while the object is still complete, and
 * the destructor is defaulted. These tests check that deinitialize() fully stops the controller, so that the following
 * delete has nothing left to do and runs cleanly.
 *
 * Notifications: a notification event can arrive after the device controller was stopped, and handling an error
 * notification can stop the controller itself. These tests check that executeEvent() then does not use the ended
 * controller.
 *
 * The FB owns one device controller for its lifetime and starts its thread again on every restart, so init() and
 * deInit() of the mock count the runs of the controller. The controller thread only runs init() and runLoop(); deInit()
 * is called by the FB when it stops the controller, after the thread has ended.
 */
namespace forte::io::test {

  namespace {
    struct SControllerProbe {
        std::atomic<bool> mRunLoopEntered{false};
        std::atomic<int> mRunLoopEntries{0};
        //! error the running controller reports next, consumed by runLoop()
        std::atomic<const char *> mRunLoopError{nullptr};
        //! when true, runLoop() returns right away without an error
        std::atomic<bool> mRunLoopReturns{false};
        std::atomic<int> mDeInitCalls{0};
        //! number of deInit() calls made on a controller thread, which must never happen
        std::atomic<int> mDeInitsOnControllerThread{0};
        std::atomic<bool> mFailInit{false};
        std::atomic<int> mInitCalls{0};
        //! number of upcoming controller init() calls that report an error
        std::atomic<int> mFailingInits{0};
        int mOnDeinitializeCalls = 0;
        bool mControllerEndedOnDeinitialize = false;
        int mOnStartupCalls = 0;

        void reset() {
          mRunLoopEntries = 0;
          mRunLoopError = nullptr;
          mRunLoopReturns = false;
          mOnStartupCalls = 0;
          mOnDeinitializeCalls = 0;
          mControllerEndedOnDeinitialize = false;
          mFailingInits = 0;
          mInitCalls = 0;
          mRunLoopEntered = false;
          mDeInitCalls = 0;
          mDeInitsOnControllerThread = 0;
          mFailInit = false;
        }
    };

    SControllerProbe gProbe;

    //! set by init() of the mock, which runs on the controller thread
    thread_local bool tlIsControllerThread = false;

    class CMockDeviceController : public IODeviceController {
      public:
        void setConfig(Config *) override {
        }

      protected:
        const char *init() override {
          tlIsControllerThread = true;
          ++gProbe.mInitCalls;
          if (gProbe.mFailInit) {
            return "init failed";
          }
          if (gProbe.mFailingInits > 0) {
            --gProbe.mFailingInits;
            return "init failed";
          }
          return nullptr;
        }

        void runLoop() override {
          ++gProbe.mRunLoopEntries;
          gProbe.mRunLoopEntered = true;
          if (gProbe.mRunLoopReturns) {
            return;
          }
          while (isAlive()) {
            if (const char *error = gProbe.mRunLoopError.exchange(nullptr); error != nullptr) {
              mError = error;
              return;
            }
            sleepThread(1);
          }
        }

        void deInit() override {
          if (tlIsControllerThread) {
            ++gProbe.mDeInitsOnControllerThread;
          }
          ++gProbe.mDeInitCalls;
        }

        IOHandle *createIOHandle(HandleDescriptor &) override {
          return nullptr;
        }
    };

    const auto cEventInputNames = std::array{"INIT"_STRID};
    const auto cEventInputTypeIds = std::array{"EInit"_STRID};
    const auto cEventOutputNames = std::array{"INITO"_STRID, "IND"_STRID};
    const auto cEventOutputTypeIds = std::array{"EInit"_STRID, "Event"_STRID};
    const auto cDataInputNames = std::array{"QI"_STRID};
    const auto cDataOutputNames = std::array{"QO"_STRID, "STATUS"_STRID};
    const SFBInterfaceSpec cFBInterfaceSpec = {
        .mEINames = cEventInputNames,
        .mEITypeNames = cEventInputTypeIds,
        .mEONames = cEventOutputNames,
        .mEOTypeNames = cEventOutputTypeIds,
        .mDINames = cDataInputNames,
        .mDONames = cDataOutputNames,
        .mDIONames = {},
        .mSocketNames = {},
        .mPlugNames = {},
    };

    class CMockIOConfigFB : public IOConfigFBController {
      public:
        explicit CMockIOConfigFB(CFBContainer &paContainer) :
            IOConfigFBController(paContainer, cFBInterfaceSpec, "MockIOConfig"_STRID, mDeviceController),
            var_QI(false_BOOL),
            var_QO(false_BOOL),
            var_STATUS(u""_WSTRING),
            conn_INITO(*this, 0),
            conn_IND(*this, 1),
            conn_QI(nullptr),
            conn_QO(*this, 0, var_QO),
            conn_STATUS(*this, 1, var_STATUS) {
        }

        using IOConfigFBController::scmEventINITID;

        StringId getFBTypeId() const override {
          return "MockIOConfig"_STRID;
        }

        /*! Start the device controller without an event chain executor.
         *
         * The startup notification of the controller is then dropped by the device execution, so the test thread
         * is the only one touching the FB and the test stays deterministic.
         */
        bool startController() {
          return init(nullptr);
        }

        //! When true, onStop is deferred like IOConfigFBMultiMaster does when slaves are attached
        bool mDeferStop = false;
        bool mStopPending = false;

        /*! Deliver a wake-up of the device controller, as the device execution would.
         *
         * Without an event chain executor the device execution drops the event, so the test delivers it on its own.
         */
        void deliverPendingNotification() {
          executeEvent(cgExternalEventID, nullptr);
        }

        //! Deliver the expired restart timer like the timer handler would (the real timer entry is removed first)
        void fireRestartTimer() {
          getTimer().unregisterTimedFB(this);
          restartTimerExpired(nullptr);
        }

        bool isWaitingToRestart() const {
          return getState() == ConfigState::WaitingToRestart;
        }

        bool isConfiguring() const {
          return getState() == ConfigState::Configuring;
        }

        bool isStopped() const {
          return getState() == ConfigState::Stopped;
        }

        bool isRunning() const {
          return getState() == ConfigState::Running;
        }

        //! Minimum run time in milliseconds after which a failure starts a new series of errors
        static constexpr unsigned int cStableRunTimeMs =
            static_cast<unsigned int>(scmStableRunTime * 1000 / cgForteTicksPerSecond);

        //! Execution state of the FB (getState() of the mock is the lifecycle state of the IO config FB)
        E_FBStates getExecutionState() const {
          return CFunctionBlock::getState();
        }

        //! When true, onStartup waits like IOConfigFBMultiMaster does for the confirmation of its slaves
        bool mDeferStartup = false;

        //! Simulate an INIT event with QI = TRUE
        void sendInitPlus() {
          var_QI = true_BOOL;
          executeEvent(scmEventINITID, nullptr);
        }

        //! Simulate an INIT event with QI = FALSE
        void sendInitMinus() {
          var_QI = false_BOOL;
          executeEvent(scmEventINITID, nullptr);
        }

        void completeDeferredStop() {
          mStopPending = false;
          IOConfigFBController::onStop(nullptr);
        }

        void onStop(CEventChainExecutionThread *const paECET) override {
          if (mDeferStop) {
            mStopPending = true;
            return;
          }
          IOConfigFBController::onStop(paECET);
        }

        CMockDeviceController mDeviceController;

        CIEC_BOOL var_QI;
        CIEC_BOOL var_QO;
        CIEC_WSTRING var_STATUS;

        CEventConnection conn_INITO;
        CEventConnection conn_IND;
        CDataConnection *conn_QI;
        COutDataConnection<CIEC_BOOL> conn_QO;
        COutDataConnection<CIEC_WSTRING> conn_STATUS;

        CIEC_ANY *getDI(size_t paIndex) override {
          return (0 == paIndex) ? &var_QI : nullptr;
        }

        CIEC_ANY *getDO(size_t paIndex) override {
          switch (paIndex) {
            case 0: return &var_QO;
            case 1: return &var_STATUS;
          }
          return nullptr;
        }

        CEventConnection *getEOConUnchecked(TPortId paIndex) override {
          switch (paIndex) {
            case 0: return &conn_INITO;
            case 1: return &conn_IND;
          }
          return nullptr;
        }

        CDataConnection **getDIConUnchecked(TPortId paIndex) override {
          return (0 == paIndex) ? &conn_QI : nullptr;
        }

        CDataConnection *getDOConUnchecked(TPortId paIndex) override {
          switch (paIndex) {
            case 0: return &conn_QO;
            case 1: return &conn_STATUS;
          }
          return nullptr;
        }

      protected:
        void onStartup(CEventChainExecutionThread *const paECET) override {
          ++gProbe.mOnStartupCalls;
          if (mDeferStartup) {
            return;
          }
          IOConfigFBController::onStartup(paECET);
        }

        void onDeinitialize() override {
          ++gProbe.mOnDeinitializeCalls;
          gProbe.mControllerEndedOnDeinitialize = !isDeviceControllerStarted();
        }

        void setConfig() override {
        }

      private:
        void readInputData(TEventID) override {
        }

        void writeOutputData(TEventID) override {
        }

        void setInitialValues() override {
        }
    };

    bool waitForRunLoop() {
      for (int i = 0; i < 2000 && !gProbe.mRunLoopEntered; ++i) {
        arch::CThread::sleepThread(1);
      }
      return gProbe.mRunLoopEntered;
    }

    /*! Creates an initialized mock FB with a running device controller which has finished its startup */
    CMockIOConfigFB *createRunningFB() {
      auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
      BOOST_REQUIRE(fb->initialize());
      BOOST_REQUIRE(fb->startController());
      BOOST_REQUIRE(fb->isDeviceControllerStarted());
      BOOST_REQUIRE(waitForRunLoop());
      fb->deliverPendingNotification();
      BOOST_REQUIRE(fb->var_QO == true);
      return fb;
    }

    //! the controller thread publishes its failure and ends, its deInit() follows when the FB stops it
    bool waitForControllerFailed(CMockIOConfigFB *paFB) {
      for (int i = 0; i < 10000 && paFB->mDeviceController.getState() != IODeviceController::ControllerState::Failed;
           ++i) {
        arch::CThread::sleepThread(1);
      }
      return paFB->mDeviceController.getState() == IODeviceController::ControllerState::Failed;
    }

    //! restarted controllers are started with a delay of mErrorCounter seconds
    bool waitForInitCalls(int paCount) {
      for (int i = 0; i < 10000 && gProbe.mInitCalls < paCount; ++i) {
        arch::CThread::sleepThread(1);
      }
      return gProbe.mInitCalls >= paCount;
    }

    /*! Lets the current device controller fail in its run loop and delivers its wake-up to the FB
     *
     * The run loop of the current controller must have been entered, the controller has published its failure
     * before the wake-up is delivered.
     */
    void failRunningController(CMockIOConfigFB *paFB, const char *paError) {
      for (int i = 0; i < 2000 && gProbe.mRunLoopEntries < gProbe.mInitCalls; ++i) {
        arch::CThread::sleepThread(1);
      }
      BOOST_REQUIRE(gProbe.mRunLoopEntries == gProbe.mInitCalls);
      gProbe.mRunLoopError = paError;
      BOOST_REQUIRE(waitForControllerFailed(paFB));
      paFB->deliverPendingNotification();
    }

    /*! Lets the current device controller reach its run loop and finishes its startup
     *
     * Used after a restart, whose startup notification the device execution drops.
     */
    void completeStartup(CMockIOConfigFB *paFB) {
      for (int i = 0; i < 2000 && gProbe.mRunLoopEntries < gProbe.mInitCalls; ++i) {
        arch::CThread::sleepThread(1);
      }
      BOOST_REQUIRE(gProbe.mRunLoopEntries == gProbe.mInitCalls);
      paFB->deliverPendingNotification();
      BOOST_REQUIRE(paFB->isRunning());
      BOOST_REQUIRE(paFB->var_QO == true);
    }

    struct SProbeFixture {
        SProbeFixture() {
          gProbe.reset();
        }

        ~SProbeFixture() {
          // deInit() is always called by the FB, never on the controller thread
          BOOST_TEST(gProbe.mDeInitsOnControllerThread == 0);
        }
    };
  } // namespace

  BOOST_FIXTURE_TEST_SUITE(IOConfigFBController_Shutdown, SProbeFixture)

  BOOST_AUTO_TEST_CASE(deinitializeStopsRunningController) {
    CMockIOConfigFB *fb = createRunningFB();

    fb->deinitialize();

    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "Stopped");

    delete fb;

    // the defaulted destructor must not touch the already ended controller
    BOOST_TEST(gProbe.mDeInitCalls == 1);
  }

  BOOST_AUTO_TEST_CASE(deleteFBStopsRunningController) {
    CMockIOConfigFB *fb = createRunningFB();

    BOOST_TEST(forte::deleteFB(fb));

    BOOST_TEST(gProbe.mDeInitCalls == 1);
  }

  BOOST_AUTO_TEST_CASE(deinitializeWithoutControllerIsNoop) {
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    BOOST_REQUIRE(fb->initialize());

    fb->deinitialize();
    fb->deinitialize();

    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(std::string(fb->var_STATUS.getValue()).empty());
    BOOST_TEST(gProbe.mInitCalls == 0);

    delete fb;
  }

  //! The cleanup hook of derived FBs runs once, after the device controller has been stopped
  BOOST_AUTO_TEST_CASE(onDeinitializeRunsAfterControllerIsStopped) {
    CMockIOConfigFB *fb = createRunningFB();

    fb->deinitialize();

    BOOST_TEST(gProbe.mOnDeinitializeCalls == 1);
    BOOST_TEST(gProbe.mControllerEndedOnDeinitialize);
    delete fb;
  }

  //! Stopping right after the start must neither crash nor hang, and every init() must be paired with a deInit()
  BOOST_AUTO_TEST_CASE(stopRightAfterStartPairsInitAndDeInit) {
    for (int i = 0; i < 100; ++i) {
      auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
      BOOST_REQUIRE(fb->initialize());
      BOOST_REQUIRE(fb->startController());

      fb->deinitialize();
      delete fb;
    }

    BOOST_TEST(gProbe.mInitCalls == gProbe.mDeInitCalls);
  }

  //! The same device controller is started and stopped again and again; every stop waits for the end of its run
  BOOST_AUTO_TEST_CASE(controllerCanBeRestartedManyTimes) {
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    BOOST_REQUIRE(fb->initialize());

    for (int i = 0; i < 100; ++i) {
      const int runLoopEntries = gProbe.mRunLoopEntries;
      fb->sendInitPlus();
      BOOST_REQUIRE(fb->isDeviceControllerStarted());
      if (i % 2 == 1) {
        // every second run reaches its run loop, the others are stopped right after the start
        for (int j = 0; j < 2000 && gProbe.mRunLoopEntries == runLoopEntries; ++j) {
          arch::CThread::sleepThread(1);
        }
        BOOST_REQUIRE(gProbe.mRunLoopEntries == runLoopEntries + 1);
      }

      fb->sendInitMinus();

      BOOST_REQUIRE(!fb->isDeviceControllerStarted());
      BOOST_REQUIRE(fb->isStopped());
      // the stop has waited for the controller thread, so its run is complete
      BOOST_REQUIRE(gProbe.mInitCalls == gProbe.mDeInitCalls);
    }
    BOOST_TEST(gProbe.mRunLoopEntries >= 50);

    fb->deinitialize();
    delete fb;
  }

  BOOST_AUTO_TEST_SUITE_END()

  BOOST_FIXTURE_TEST_SUITE(IOConfigFBController_ErrorRestart, SProbeFixture)

  //! Synchronous onStop (GPIOChip and every plain IOConfigFBController): an error stops the controller and the
  //! restart timer starts it again
  BOOST_AUTO_TEST_CASE(errorRestartsControllerSyncStop) {
    CMockIOConfigFB *fb = createRunningFB();

    failRunningController(fb, "boom");

    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(fb->isWaitingToRestart());
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "boom");

    fb->fireRestartTimer();

    BOOST_TEST(fb->isDeviceControllerStarted());
    BOOST_TEST(waitForInitCalls(2));

    fb->deinitialize();
    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(gProbe.mDeInitCalls == 2);
    delete fb;
  }

  //! After scmMaxErrors (5) consecutive errors the FB must give up and not restart again
  BOOST_AUTO_TEST_CASE(errorRestartStopsAfterMaxErrors) {
    CMockIOConfigFB *fb = createRunningFB();

    for (int i = 1; i <= 4; ++i) {
      failRunningController(fb, "boom");
      BOOST_TEST(fb->isWaitingToRestart());
      fb->fireRestartTimer();
      BOOST_TEST(waitForInitCalls(i + 1));
    }
    failRunningController(fb, "final");
    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(!fb->isWaitingToRestart());
    BOOST_TEST(gProbe.mInitCalls == 5);
    BOOST_TEST(gProbe.mDeInitCalls == 5);
    BOOST_TEST(fb->var_QO == false);

    delete fb;
  }

  //! Deferred onStop (IOConfigFBMultiMaster with attached slaves): the restart timer starts once stopped() is reached
  BOOST_AUTO_TEST_CASE(errorRestartsControllerDeferredStop) {
    CMockIOConfigFB *fb = createRunningFB();
    fb->mDeferStop = true;

    failRunningController(fb, "boom");
    BOOST_TEST(fb->mStopPending);
    BOOST_TEST(fb->isDeviceControllerStarted());
    BOOST_TEST(!fb->isWaitingToRestart());

    // slaves confirm the stop -> stopped() is called
    fb->completeDeferredStop();
    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(fb->isWaitingToRestart());

    fb->fireRestartTimer();
    BOOST_TEST(waitForInitCalls(2));

    fb->mDeferStop = false;
    fb->deinitialize();
    delete fb;
  }

  //! An error delivered through executeEvent ends the controller; executeEvent must not use it afterwards
  BOOST_AUTO_TEST_CASE(errorNotificationRestartsController) {
    gProbe.mFailingInits = 1;
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    BOOST_REQUIRE(fb->initialize());
    BOOST_REQUIRE(fb->startController());
    BOOST_REQUIRE(waitForControllerFailed(fb));

    fb->deliverPendingNotification();

    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(fb->isWaitingToRestart());
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "init failed");

    fb->fireRestartTimer();
    BOOST_TEST(fb->isDeviceControllerStarted());
    BOOST_TEST(waitForRunLoop());

    fb->deinitialize();
    delete fb;
  }

  //! After the last allowed error the controller stays ended; executeEvent must not use it
  BOOST_AUTO_TEST_CASE(errorNotificationGivesUpAfterMaxErrors) {
    gProbe.mFailingInits = 5;
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    BOOST_REQUIRE(fb->initialize());
    BOOST_REQUIRE(fb->startController());

    for (int i = 1; i <= 5; ++i) {
      BOOST_REQUIRE(waitForControllerFailed(fb));
      fb->deliverPendingNotification();
      if (i < 5) {
        BOOST_REQUIRE(fb->isWaitingToRestart());
        fb->fireRestartTimer();
      }
    }

    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(!fb->isWaitingToRestart());
    BOOST_TEST(gProbe.mInitCalls == 5);
    BOOST_TEST(gProbe.mDeInitCalls == 5);
    BOOST_TEST(fb->var_QO == false);

    delete fb;
  }

  //! Failures right after a successful startup count as failed starts: the FB gives up after scmMaxErrors (5)
  //! (regression: the startup reset the error counter, so a bus failing after its startup restarted forever)
  BOOST_AUTO_TEST_CASE(failuresRightAfterStartupGiveUp) {
    CMockIOConfigFB *fb = createRunningFB();

    for (int i = 1; i <= 4; ++i) {
      failRunningController(fb, "boom");
      BOOST_REQUIRE(fb->isWaitingToRestart());
      fb->fireRestartTimer();
      BOOST_REQUIRE(waitForInitCalls(i + 1));
      completeStartup(fb);
    }
    failRunningController(fb, "final");

    BOOST_TEST(fb->isStopped());
    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(gProbe.mInitCalls == 5);
    BOOST_TEST(gProbe.mDeInitCalls == 5);
    BOOST_TEST(fb->var_QO == false);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "final");

    delete fb;
  }

  //! A failure after the controller has run for scmStableRunTime starts a new series of errors
  //! (waits scmStableRunTime, 10 s, in real time)
  BOOST_AUTO_TEST_CASE(failureAfterStableRunResetsErrors) {
    CMockIOConfigFB *fb = createRunningFB();

    // four failures right after the startup, the next one would be the last allowed error
    for (int i = 1; i <= 4; ++i) {
      failRunningController(fb, "boom");
      BOOST_REQUIRE(fb->isWaitingToRestart());
      fb->fireRestartTimer();
      BOOST_REQUIRE(waitForInitCalls(i + 1));
      completeStartup(fb);
    }

    // the controller runs long enough, its failure starts a new series of errors
    arch::CThread::sleepThread(CMockIOConfigFB::cStableRunTimeMs + 500);
    failRunningController(fb, "boom");
    BOOST_TEST(fb->isWaitingToRestart());

    fb->deinitialize();
    delete fb;
  }

  //! INIT- and INIT+ of the application reset the error counter
  BOOST_AUTO_TEST_CASE(applicationInitResetsErrors) {
    gProbe.mFailingInits = 4;
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    BOOST_REQUIRE(fb->initialize());
    fb->sendInitPlus();
    for (int i = 1; i <= 4; ++i) {
      BOOST_REQUIRE(waitForControllerFailed(fb));
      fb->deliverPendingNotification();
      BOOST_REQUIRE(fb->isWaitingToRestart());
      if (i < 4) {
        fb->fireRestartTimer();
      }
    }

    fb->sendInitMinus();
    BOOST_REQUIRE(fb->isStopped());

    // without the reset the next failure would be the fifth error in a row and the FB would give up
    gProbe.mFailingInits = 1;
    fb->sendInitPlus();
    BOOST_REQUIRE(waitForControllerFailed(fb));
    fb->deliverPendingNotification();
    BOOST_TEST(fb->isWaitingToRestart());

    fb->deinitialize();
    delete fb;
  }

  //! INIT+ while the stop after an error is pending starts the controller once stopped, without the restart timer
  BOOST_AUTO_TEST_CASE(initPlusWhileRestartingStartsWhenStopped) {
    CMockIOConfigFB *fb = createRunningFB();
    fb->mDeferStop = true;

    failRunningController(fb, "boom");
    fb->sendInitPlus();
    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(fb->isDeviceControllerStarted());

    fb->completeDeferredStop();
    BOOST_TEST(!fb->isWaitingToRestart());
    BOOST_TEST(fb->isDeviceControllerStarted());
    BOOST_TEST(waitForInitCalls(2));

    fb->mDeferStop = false;
    fb->deinitialize();
    delete fb;
  }

  //! INIT+ while the restart timer runs starts the controller right away; the late timer event is ignored
  BOOST_AUTO_TEST_CASE(initPlusWhileWaitingToRestartStartsNow) {
    CMockIOConfigFB *fb = createRunningFB();

    failRunningController(fb, "boom");
    BOOST_REQUIRE(fb->isWaitingToRestart());

    fb->sendInitPlus();
    BOOST_TEST(!fb->isWaitingToRestart());
    BOOST_TEST(fb->isDeviceControllerStarted());
    BOOST_TEST(waitForInitCalls(2));

    fb->fireRestartTimer();
    completeStartup(fb);
    BOOST_TEST(gProbe.mInitCalls == 2);

    fb->deinitialize();
    delete fb;
  }

  //! Errors reported while the controller is already being stopped do not count as new errors
  BOOST_AUTO_TEST_CASE(errorWhileStoppingIsIgnored) {
    CMockIOConfigFB *fb = createRunningFB();
    fb->mDeferStop = true;

    failRunningController(fb, "first");
    // the failed controller wakes up the FB again while its stop is still pending
    fb->deliverPendingNotification();
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "first");

    fb->completeDeferredStop();
    fb->fireRestartTimer();
    BOOST_TEST(waitForInitCalls(2));

    fb->mDeferStop = false;
    fb->deinitialize();
    delete fb;
  }

  //! An INIT- while the deferred stop of a recovery attempt is pending must cancel the restart
  BOOST_AUTO_TEST_CASE(initMinusCancelsPendingRestart) {
    CMockIOConfigFB *fb = createRunningFB();
    fb->mDeferStop = true;

    failRunningController(fb, "boom");
    BOOST_TEST(fb->mStopPending);

    fb->sendInitMinus();
    fb->completeDeferredStop();

    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(!fb->isWaitingToRestart());
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "Stopped");

    delete fb;
  }

  //! An INIT- while the restart timer runs cancels the restart; a late timer event is ignored
  BOOST_AUTO_TEST_CASE(initMinusCancelsRestartTimer) {
    CMockIOConfigFB *fb = createRunningFB();

    failRunningController(fb, "boom");
    BOOST_REQUIRE(fb->isWaitingToRestart());

    fb->sendInitMinus();
    BOOST_TEST(!fb->isWaitingToRestart());
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "Stopped");

    fb->fireRestartTimer();
    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(!fb->isDeviceControllerStarted());

    delete fb;
  }

  //! Deleting the FB while the restart timer runs removes the timer entry, the FB must not be triggered afterwards
  BOOST_AUTO_TEST_CASE(deleteWhileWaitingToRestart) {
    CMockIOConfigFB *fb = createRunningFB();

    failRunningController(fb, "boom");
    BOOST_REQUIRE(fb->isWaitingToRestart());

    BOOST_TEST(forte::deleteFB(fb));
    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(gProbe.mDeInitCalls == 1);

    // the restart timer (1 s) would have expired by now; a remaining timer entry would access the deleted FB
    arch::CThread::sleepThread(1500);
  }

  //! A controller failing right after a successful init must not lose its error, even if the FB wakes up only once
  BOOST_AUTO_TEST_CASE(failureRightAfterStartupIsNotLost) {
    gProbe.mRunLoopError = "early failure";
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    BOOST_REQUIRE(fb->initialize());
    BOOST_REQUIRE(fb->startController());
    BOOST_REQUIRE(waitForControllerFailed(fb));

    fb->deliverPendingNotification();

    BOOST_TEST(fb->isWaitingToRestart());
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "early failure");
    BOOST_TEST(gProbe.mOnStartupCalls == 0);

    fb->deinitialize();
    delete fb;
  }

  //! A wake-up of the already stopped controller must not be taken for the expired restart timer
  BOOST_AUTO_TEST_CASE(staleWakeUpWhileWaitingIsIgnored) {
    CMockIOConfigFB *fb = createRunningFB();

    failRunningController(fb, "boom");
    BOOST_REQUIRE(fb->isWaitingToRestart());

    fb->deliverPendingNotification();

    BOOST_TEST(fb->isWaitingToRestart());
    BOOST_TEST(gProbe.mInitCalls == 1);

    fb->deinitialize();
    delete fb;
  }

  //! Repeated wake-ups of a running controller start the startup only once
  BOOST_AUTO_TEST_CASE(startupRunsOnlyOnce) {
    CMockIOConfigFB *fb = createRunningFB();

    fb->deliverPendingNotification();
    fb->deliverPendingNotification();

    BOOST_TEST(gProbe.mOnStartupCalls == 1);
    BOOST_TEST(fb->var_QO == true);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "OK");

    fb->deinitialize();
    delete fb;
  }

  //! An external event without a state change changes nothing
  BOOST_AUTO_TEST_CASE(eventWithoutStateChangeIsIgnored) {
    CMockIOConfigFB *fb = createRunningFB();

    fb->deliverPendingNotification();

    BOOST_TEST(fb->isDeviceControllerStarted());
    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(gProbe.mDeInitCalls == 0);

    fb->deinitialize();
    delete fb;
  }

  BOOST_AUTO_TEST_SUITE_END()

  BOOST_FIXTURE_TEST_SUITE(IOConfigFBController_Notification, SProbeFixture)

  BOOST_AUTO_TEST_CASE(notificationAfterStopIsDropped) {
    CMockIOConfigFB *fb = createRunningFB();
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));

    // INIT with QI = FALSE stops the device controller
    fb->var_QI = false_BOOL;
    fb->receiveInputEvent(CMockIOConfigFB::scmEventINITID, nullptr);
    BOOST_REQUIRE(!fb->isDeviceControllerStarted());
    BOOST_REQUIRE(gProbe.mDeInitCalls == 1);

    // deliver the notification event of the stopped controller, as the event chain would
    fb->receiveInputEvent(cgExternalEventID, nullptr);

    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "Stopped");

    BOOST_TEST(forte::deleteFB(fb));
  }

  BOOST_AUTO_TEST_CASE(errorNotificationThatStopsControllerIsHandled) {
    gProbe.mFailInit = true;
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    BOOST_REQUIRE(fb->initialize());
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    BOOST_REQUIRE(fb->startController());

    // each failed start is retried after the restart timer; the fifth error stops the controller
    for (int errors = 1; errors <= 5; ++errors) {
      BOOST_REQUIRE(fb->isDeviceControllerStarted());
      BOOST_REQUIRE(waitForControllerFailed(fb));
      fb->receiveInputEvent(cgExternalEventID, nullptr);
      if (errors < 5) {
        BOOST_REQUIRE(fb->isWaitingToRestart());
        fb->fireRestartTimer();
      }
    }

    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(!fb->isWaitingToRestart());
    BOOST_TEST(gProbe.mDeInitCalls == 5);
    BOOST_TEST(false == fb->var_QO);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "init failed");

    BOOST_TEST(forte::deleteFB(fb));
  }

  //! A failed controller keeps its resources until the FB stops it, attached FBs may still use them
  BOOST_AUTO_TEST_CASE(failedControllerIsDeinitializedWhenStopped) {
    CMockIOConfigFB *fb = createRunningFB();
    fb->mDeferStop = true;

    gProbe.mRunLoopError = "boom";
    BOOST_REQUIRE(waitForControllerFailed(fb));
    // give a controller thread that would deinitialize on its own the time to do so
    arch::CThread::sleepThread(50);
    BOOST_TEST(gProbe.mDeInitCalls == 0);

    fb->deliverPendingNotification();
    BOOST_TEST(fb->mStopPending);
    BOOST_TEST(gProbe.mDeInitCalls == 0);

    // the attached FBs confirm the stop, only now the controller releases its resources
    fb->completeDeferredStop();
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(fb->isWaitingToRestart());

    fb->mDeferStop = false;
    fb->deinitialize();
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    delete fb;
  }

  //! A run loop returning without an error while the controller is still active is reported as failure
  BOOST_AUTO_TEST_CASE(runLoopEndingUnexpectedlyFails) {
    gProbe.mRunLoopReturns = true;
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    BOOST_REQUIRE(fb->initialize());
    BOOST_REQUIRE(fb->startController());
    BOOST_REQUIRE(waitForControllerFailed(fb));

    fb->deliverPendingNotification();

    BOOST_TEST(fb->isWaitingToRestart());
    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "Run loop ended unexpectedly");

    fb->deinitialize();
    delete fb;
  }

  BOOST_AUTO_TEST_SUITE_END()

  /* Execution state changes of the FB (Stop, Start, Kill, Reset).
   *
   * The test resource keeps running, so events for a stopped FB are dropped. A Start then has to catch up. The mock
   * has no event chain executor, so the wake-up of the catch-up is delivered by the test (deliverPendingNotification).
   */
  BOOST_FIXTURE_TEST_SUITE(IOConfigFBController_ExecutionState, SProbeFixture)

  //! Kill stops the device controller synchronously, as a deletion does
  BOOST_AUTO_TEST_CASE(killStopsController) {
    CMockIOConfigFB *fb = createRunningFB();
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));

    BOOST_CHECK(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Kill));

    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(fb->isStopped());
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(fb->var_QO == false);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "Stopped");

    delete fb;
  }

  //! After Kill, Reset, and Start the FB can be initialized again
  BOOST_AUTO_TEST_CASE(killResetStartAllowsInitAgain) {
    CMockIOConfigFB *fb = createRunningFB();
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Kill));
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Reset));
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));

    gProbe.mRunLoopEntered = false;
    fb->sendInitPlus();
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_REQUIRE(fb->isDeviceControllerStarted());
    BOOST_REQUIRE(waitForRunLoop());
    fb->deliverPendingNotification();
    BOOST_TEST(fb->var_QO == true);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "OK");

    fb->deinitialize();
    delete fb;
  }

  //! A Kill of a stopped FB is refused by the FB, but its device controller must be stopped anyway
  BOOST_AUTO_TEST_CASE(killOfStoppedFBStopsController) {
    CMockIOConfigFB *fb = createRunningFB();
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Stop));

    fb->changeExecutionState(EMGMCommandType::Kill);

    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "Stopped");

    delete fb;
  }

  //! Stop keeps the device controller running, a following Reset stops it
  BOOST_AUTO_TEST_CASE(stopKeepsControllerResetStopsIt) {
    CMockIOConfigFB *fb = createRunningFB();
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));

    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Stop));
    BOOST_TEST(fb->isDeviceControllerStarted());
    BOOST_TEST(gProbe.mDeInitCalls == 0);

    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Reset));
    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(fb->isStopped());
    BOOST_TEST(gProbe.mDeInitCalls == 1);

    delete fb;
  }

  //! Kill while the restart timer runs cancels the restart
  BOOST_AUTO_TEST_CASE(killWhileWaitingToRestartCancelsRestart) {
    CMockIOConfigFB *fb = createRunningFB();
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    failRunningController(fb, "boom");
    BOOST_REQUIRE(fb->isWaitingToRestart());

    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Kill));
    BOOST_TEST(fb->isStopped());

    // a late timer wake-up must not start a controller
    fb->deliverPendingNotification();
    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(!fb->isDeviceControllerStarted());

    delete fb;
  }

  //! A failure of the device controller while the FB was stopped is handled after the Start
  BOOST_AUTO_TEST_CASE(failureWhileStoppedIsHandledOnStart) {
    CMockIOConfigFB *fb = createRunningFB();
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Stop));

    // the wake-up of the failed controller is dropped while the FB is stopped
    gProbe.mRunLoopError = "boom";
    BOOST_REQUIRE(waitForControllerFailed(fb));

    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    fb->deliverPendingNotification();

    BOOST_TEST(fb->isWaitingToRestart());
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "boom");

    fb->deinitialize();
    delete fb;
  }

  //! A startup waiting for its confirmation while the FB was stopped is restarted after the Start
  BOOST_AUTO_TEST_CASE(pendingStartupIsRestartedOnStart) {
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    fb->mDeferStartup = true;
    BOOST_REQUIRE(fb->initialize());
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    BOOST_REQUIRE(fb->startController());
    BOOST_REQUIRE(waitForRunLoop());
    fb->deliverPendingNotification();
    BOOST_REQUIRE(fb->isConfiguring());

    // the confirmation of the startup is dropped while the FB is stopped
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Stop));
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    fb->deliverPendingNotification();

    BOOST_TEST(fb->isWaitingToRestart());
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "Startup interrupted by a stop of the FB.");

    fb->deinitialize();
    delete fb;
  }

  //! Without a Stop, a wake-up during a pending startup does not restart the controller
  BOOST_AUTO_TEST_CASE(pendingStartupWithoutStopIsKept) {
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    fb->mDeferStartup = true;
    BOOST_REQUIRE(fb->initialize());
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    BOOST_REQUIRE(fb->startController());
    BOOST_REQUIRE(waitForRunLoop());
    fb->deliverPendingNotification();
    BOOST_REQUIRE(fb->isConfiguring());

    fb->deliverPendingNotification();

    BOOST_TEST(fb->isConfiguring());
    BOOST_TEST(fb->isDeviceControllerStarted());
    BOOST_TEST(gProbe.mOnStartupCalls == 1);

    fb->deinitialize();
    delete fb;
  }

  //! A stop waiting for its confirmation while the FB was stopped is completed after the Start
  BOOST_AUTO_TEST_CASE(pendingStopIsCompletedOnStart) {
    CMockIOConfigFB *fb = createRunningFB();
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    fb->mDeferStop = true;
    failRunningController(fb, "boom");
    BOOST_REQUIRE(fb->mStopPending);

    // the confirmation of the stop is dropped while the FB is stopped
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Stop));
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    fb->deliverPendingNotification();

    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(fb->isWaitingToRestart());

    fb->fireRestartTimer();
    BOOST_TEST(waitForInitCalls(2));

    fb->mDeferStop = false;
    fb->deinitialize();
    delete fb;
  }

  //! A restart timer which expired while the FB was stopped restarts the controller after the Start
  BOOST_AUTO_TEST_CASE(restartTimerExpiredWhileStoppedRestartsOnStart) {
    CMockIOConfigFB *fb = createRunningFB();
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    failRunningController(fb, "boom");
    BOOST_REQUIRE(fb->isWaitingToRestart());

    // the timer event (1 s) is dropped while the FB is stopped
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Stop));
    arch::CThread::sleepThread(1100);
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    fb->deliverPendingNotification();

    BOOST_TEST(waitForInitCalls(2));

    fb->deinitialize();
    delete fb;
  }

  //! Kill and deletion afterwards: the second shutdown has nothing left to do
  BOOST_AUTO_TEST_CASE(deleteAfterKill) {
    CMockIOConfigFB *fb = createRunningFB();
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Start));
    BOOST_REQUIRE(EMGMResponse::Ready == fb->changeExecutionState(EMGMCommandType::Kill));

    fb->deinitialize();
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(gProbe.mOnDeinitializeCalls == 1);

    delete fb;
  }

  BOOST_AUTO_TEST_SUITE_END()

  /* INIT+ of the application while the FB is not Stopped.
   *
   * The mock has no event chain executor, so sent INITO events are not observable; the tests check QO, STATUS, and the
   * runs of the device controller instead.
   */
  BOOST_FIXTURE_TEST_SUITE(IOConfigFBController_InitPlus, SProbeFixture)

  //! INIT+ while a stop of an INIT- is pending is carried out when the stop is done
  //! (regression: it was refused and the FB ended in Stopped)
  BOOST_AUTO_TEST_CASE(initPlusDuringStopIsCarriedOutWhenStopped) {
    CMockIOConfigFB *fb = createRunningFB();
    fb->mDeferStop = true;

    fb->sendInitMinus();
    BOOST_REQUIRE(fb->mStopPending);
    fb->sendInitPlus();
    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(gProbe.mDeInitCalls == 0);

    fb->completeDeferredStop();
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(fb->isDeviceControllerStarted());
    BOOST_TEST(waitForInitCalls(2));
    completeStartup(fb);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "OK");

    fb->mDeferStop = false;
    fb->deinitialize();
    delete fb;
  }

  //! An INIT- after the pending INIT+ cancels it
  BOOST_AUTO_TEST_CASE(initMinusCancelsPendingInitPlus) {
    CMockIOConfigFB *fb = createRunningFB();
    fb->mDeferStop = true;

    fb->sendInitMinus();
    fb->sendInitPlus();
    fb->sendInitMinus();
    fb->completeDeferredStop();

    BOOST_TEST(fb->isStopped());
    BOOST_TEST(!fb->isDeviceControllerStarted());
    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(fb->var_QO == false);

    delete fb;
  }

  //! INIT+ to a running FB (e.g., E_RESTART.WARM after a Stop and Start of the resource) confirms the running IO
  //! (regression: it was answered with QO = FALSE while the IO kept running)
  BOOST_AUTO_TEST_CASE(initPlusWhileRunningConfirms) {
    CMockIOConfigFB *fb = createRunningFB();

    fb->sendInitPlus();

    BOOST_TEST(fb->isRunning());
    BOOST_TEST(fb->var_QO == true);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "OK");
    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(gProbe.mDeInitCalls == 0);

    fb->deinitialize();
    delete fb;
  }

  //! INIT+ during the startup leaves the startup alone, its INITO answers the INIT+
  BOOST_AUTO_TEST_CASE(initPlusDuringStartupIsIgnored) {
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    fb->mDeferStartup = true;
    BOOST_REQUIRE(fb->initialize());
    BOOST_REQUIRE(fb->startController());
    BOOST_REQUIRE(waitForRunLoop());
    fb->deliverPendingNotification();
    BOOST_REQUIRE(fb->isConfiguring());

    fb->sendInitPlus();

    BOOST_TEST(fb->isConfiguring());
    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(gProbe.mOnStartupCalls == 1);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "Waiting for initialization..");

    fb->deinitialize();
    delete fb;
  }

  //! Deleting the FB while an INIT+ is pending stops the controller and does not start it again
  BOOST_AUTO_TEST_CASE(deleteWithPendingInitPlus) {
    CMockIOConfigFB *fb = createRunningFB();
    fb->mDeferStop = true;

    fb->sendInitMinus();
    fb->sendInitPlus();
    BOOST_TEST(forte::deleteFB(fb));

    BOOST_TEST(gProbe.mInitCalls == 1);
    BOOST_TEST(gProbe.mDeInitCalls == 1);
  }

  BOOST_AUTO_TEST_SUITE_END()

} // namespace forte::io::test
