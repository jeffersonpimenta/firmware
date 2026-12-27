#include "Arduino.h"
#include "TestUtil.h"
#include "modules/irrigation/ValveController.h"
#include <unity.h>

class MockDriver : public IValveDriver
{
  public:
    int opens[ValveController::MAX_VALVES] = {};
    int closes[ValveController::MAX_VALVES] = {};
    void pulse(uint8_t index, bool open) override
    {
        if (open)
            opens[index]++;
        else
            closes[index]++;
    }
};

void setUp(void) {}
void tearDown(void) {}

static void test_open_pulsesOnceAndTracksState()
{
    MockDriver d;
    ValveController vc(d, 2);
    TEST_ASSERT_EQUAL(ValveController::Result::OK, vc.open(0, 60, 0, 1000));
    TEST_ASSERT_TRUE(vc.isOpen(0));
    TEST_ASSERT_EQUAL_INT(1, d.opens[0]);
    TEST_ASSERT_EQUAL_UINT8(0b01, vc.stateBitmap());
}

static void test_failsafeTimer_closesOnExpiry()
{
    MockDriver d;
    ValveController vc(d, 2);
    vc.open(0, 60, 0, 1000);
    vc.tick(1000 + 59999);
    TEST_ASSERT_TRUE(vc.isOpen(0));
    vc.tick(1000 + 60000);
    TEST_ASSERT_FALSE(vc.isOpen(0));
    TEST_ASSERT_EQUAL_INT(1, d.closes[0]);
}

static void test_renewal_restartsTimerWithoutRepulse()
{
    MockDriver d;
    ValveController vc(d, 2);
    vc.open(0, 60, 0, 1000);
    // Renovação (spec §4.2): abrir de novo estende, não repulsa
    TEST_ASSERT_EQUAL(ValveController::Result::OK, vc.open(0, 60, 0, 50000));
    TEST_ASSERT_EQUAL_INT(1, d.opens[0]);
    vc.tick(1000 + 60000); // timer antigo já teria expirado
    TEST_ASSERT_TRUE(vc.isOpen(0));
    vc.tick(50000 + 60000);
    TEST_ASSERT_FALSE(vc.isOpen(0));
}

static void test_durationClampedToCompiledCeiling()
{
    MockDriver d;
    ValveController vc(d, 1);
    vc.open(0, 999999, 0, 0); // pede ~11 dias
    vc.tick(ValveController::MAX_OPEN_SECONDS * 1000u - 1);
    TEST_ASSERT_TRUE(vc.isOpen(0));
    vc.tick(ValveController::MAX_OPEN_SECONDS * 1000u);
    TEST_ASSERT_FALSE(vc.isOpen(0)); // teto de 120 min venceu
}

static void test_configMaxTightensDuration()
{
    MockDriver d;
    ValveController vc(d, 1);
    vc.open(0, 3600, 600, 0); // config local limita a 10 min
    vc.tick(600 * 1000u);
    TEST_ASSERT_FALSE(vc.isOpen(0));
}

static void test_batteryLockout_blocksOpenAllowsClose()
{
    MockDriver d;
    ValveController vc(d, 1);
    vc.open(0, 60, 0, 0);
    TEST_ASSERT_EQUAL_INT(1, d.opens[0]); // exatamente um pulso de abertura
    vc.setBatteryLockout(true);
    TEST_ASSERT_EQUAL(ValveController::Result::BATTERY_LOW, vc.open(0, 60, 0, 1000));
    TEST_ASSERT_EQUAL(ValveController::Result::OK, vc.close(0)); // fechar sempre aceito
    TEST_ASSERT_FALSE(vc.isOpen(0));
    TEST_ASSERT_EQUAL_INT(1, d.opens[0]); // nenhum segundo pulso de abertura disparado
}

static void test_invalidIdAndZeroDuration_rejected()
{
    MockDriver d;
    ValveController vc(d, 2);
    TEST_ASSERT_EQUAL(ValveController::Result::INVALID_ID, vc.open(2, 60, 0, 0));
    TEST_ASSERT_EQUAL(ValveController::Result::ZERO_DURATION, vc.open(0, 0, 0, 0));
    TEST_ASSERT_EQUAL(ValveController::Result::INVALID_ID, vc.close(5));
}

static void test_tickHandlesMillisRollover()
{
    MockDriver d;
    ValveController vc(d, 1);
    vc.open(0, 60, 0, 0xFFFFF000u); // expira depois do wrap de millis()
    vc.tick(0xFFFFFF00u);
    TEST_ASSERT_TRUE(vc.isOpen(0));
    vc.tick(0xFFFFF000u + 60000); // wrapped
    TEST_ASSERT_FALSE(vc.isOpen(0));
}

static void test_closeAll()
{
    MockDriver d;
    ValveController vc(d, 3);
    vc.open(0, 60, 0, 0);
    vc.open(2, 60, 0, 0);
    vc.closeAll();
    TEST_ASSERT_EQUAL_UINT8(0, vc.stateBitmap());
    TEST_ASSERT_EQUAL_INT(1, d.closes[0]); // válvula 0 recebeu pulso de fechamento
    TEST_ASSERT_EQUAL_INT(1, d.closes[2]); // válvula 2 recebeu pulso de fechamento
}

static void test_forceCloseAll_pulsesEveryValveOnFreshController()
{
    MockDriver d;
    ValveController vc(d, 3);
    // Controlador recém-criado: slots internos são open=false, mas
    // forceCloseAll() deve pulsar TODOS incondicionalmente (reset após solenóide aberto).
    vc.forceCloseAll();
    TEST_ASSERT_EQUAL_INT(1, d.closes[0]);
    TEST_ASSERT_EQUAL_INT(1, d.closes[1]);
    TEST_ASSERT_EQUAL_INT(1, d.closes[2]);
    TEST_ASSERT_EQUAL_UINT8(0, vc.stateBitmap());
}

static void test_setNumValves_shrinkForceClosesRemoved()
{
    MockDriver d;
    ValveController vc(d, 4);
    vc.open(3, 60, 0, 0);
    vc.setNumValves(2);
    TEST_ASSERT_FALSE(vc.isOpen(3));
    TEST_ASSERT_EQUAL_INT(1, d.closes[3]); // removida foi fechada fisicamente
    TEST_ASSERT_EQUAL(ValveController::Result::INVALID_ID, vc.open(3, 60, 0, 0));
}

static void test_setNumValves_growPulsesNewClosed()
{
    MockDriver d;
    ValveController vc(d, 1);
    vc.setNumValves(3);
    // índices novos têm estado físico desconhecido: pulso de fechar em cada um
    TEST_ASSERT_EQUAL_INT(1, d.closes[1]);
    TEST_ASSERT_EQUAL_INT(1, d.closes[2]);
    TEST_ASSERT_EQUAL(ValveController::Result::OK, vc.open(2, 60, 0, 0));
}

// A latching solenoid can miss a pulse. The user pressing "close" again must reach the coil, even though the
// controller already believes the valve is closed.
static void test_explicit_close_always_pulses()
{
    MockDriver d;
    ValveController vc(d, 2);
    vc.open(0, 60, 0, 0);
    vc.close(0);
    vc.close(0);
    TEST_ASSERT_EQUAL_INT(2, d.closes[0]);
    vc.tick(60000); // the timer only acts on open valves
    TEST_ASSERT_EQUAL_INT(2, d.closes[0]);
    TEST_ASSERT_EQUAL_INT(0, d.closes[1]);
}

// Local interlock (tank empty, line pressure...): no path may open or extend a blocked output.
static void test_blocked_valve_rejects_open_and_renewal_but_closes()
{
    MockDriver d;
    ValveController vc(d, 2);
    vc.open(0, 60, 0, 0);
    vc.setBlocked(0b01);
    TEST_ASSERT_EQUAL(ValveController::Result::BLOCKED, vc.open(0, 60, 0, 30000));
    vc.tick(60000); // rejected renewal did not extend the timer
    TEST_ASSERT_FALSE(vc.isOpen(0));
    TEST_ASSERT_EQUAL(ValveController::Result::BLOCKED, vc.open(0, 60, 0, 61000));
    TEST_ASSERT_EQUAL_INT(1, d.opens[0]);
    TEST_ASSERT_EQUAL(ValveController::Result::OK, vc.open(1, 60, 0, 61000)); // others unaffected
    TEST_ASSERT_EQUAL(ValveController::Result::OK, vc.close(0));
    vc.setBlocked(0);
    TEST_ASSERT_EQUAL(ValveController::Result::OK, vc.open(0, 60, 0, 62000));
}

static void test_remaining_time_counts_down_across_millis_wrap()
{
    MockDriver d;
    ValveController vc(d, 2);
    TEST_ASSERT_EQUAL_UINT32(0, vc.remainingS(0, 0));
    vc.open(0, 60, 0, 0xFFFFF000u);
    TEST_ASSERT_EQUAL_UINT32(60, vc.remainingS(0, 0xFFFFF000u));
    TEST_ASSERT_EQUAL_UINT32(30, vc.remainingS(0, 0xFFFFF000u + 30000));
    TEST_ASSERT_EQUAL_UINT32(1, vc.remainingS(0, 0xFFFFF000u + 60500)); // due, not ticked yet: still open
    vc.close(0);
    TEST_ASSERT_EQUAL_UINT32(0, vc.remainingS(0, 0xFFFFF000u + 30000));
    TEST_ASSERT_EQUAL_UINT32(0, vc.remainingS(7, 0)); // no such valve
}

void setup()
{
    initializeTestEnvironment();
    UNITY_BEGIN();
    RUN_TEST(test_open_pulsesOnceAndTracksState);
    RUN_TEST(test_failsafeTimer_closesOnExpiry);
    RUN_TEST(test_renewal_restartsTimerWithoutRepulse);
    RUN_TEST(test_durationClampedToCompiledCeiling);
    RUN_TEST(test_configMaxTightensDuration);
    RUN_TEST(test_batteryLockout_blocksOpenAllowsClose);
    RUN_TEST(test_invalidIdAndZeroDuration_rejected);
    RUN_TEST(test_tickHandlesMillisRollover);
    RUN_TEST(test_closeAll);
    RUN_TEST(test_forceCloseAll_pulsesEveryValveOnFreshController);
    RUN_TEST(test_setNumValves_shrinkForceClosesRemoved);
    RUN_TEST(test_setNumValves_growPulsesNewClosed);
    RUN_TEST(test_explicit_close_always_pulses);
    RUN_TEST(test_blocked_valve_rejects_open_and_renewal_but_closes);
    RUN_TEST(test_remaining_time_counts_down_across_millis_wrap);
    exit(UNITY_END());
}

void loop() {}
