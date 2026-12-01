// Comprueba en la ESP32 el controlador de la NTAG 424 DNA (M1-07, #41) reproduciendo las trazas APDU que el
// controlador de Python grabó contra el simulador (docs/contratos/vectores_424.json): mismo orden de APDU, mismos
// resultados y mismos errores. Ejecutar:  pio test -e validador -f test_tarjeta424
// El mismo recorrido sin placa: test_host/test_tarjeta424.cpp (sh test_host/run.sh).
// El canal es falso: aquí solo se mide la criptografía; el tiempo de la radio (PN532) se mide aparte.
#include <Arduino.h>
#include <Tarjeta424.h>
#include <string.h>
#include <unity.h>

#include "reproducir.h"

namespace {

char msg[400];

uint32_t reloj() { return micros(); }

}  // namespace

void test_autenticacion_ev2() {
  TEST_ASSERT_TRUE_MESSAGE(repro::probarAutenticacion(msg, sizeof(msg)), msg);
}

void test_comandos_ev2() { TEST_ASSERT_TRUE_MESSAGE(repro::probarComandos(msg, sizeof(msg)), msg); }

void test_respuestas_ev2() { TEST_ASSERT_TRUE_MESSAGE(repro::probarRespuestas(msg, sizeof(msg)), msg); }

void test_relleno() { TEST_ASSERT_TRUE_MESSAGE(repro::probarRelleno(msg, sizeof(msg)), msg); }

void test_truncado_mac() { TEST_ASSERT_TRUE_MESSAGE(repro::probarTruncado(msg, sizeof(msg)), msg); }

// Un solo test que recorre los escenarios: si uno falla, el mensaje dice cuál y en qué paso
void test_escenarios() {
  TEST_ASSERT_EQUAL_UINT32(21, vectores424::N_ESCENARIOS);
  for (size_t i = 0; i < vectores424::N_ESCENARIOS; i++) {
    msg[0] = 0;
    TEST_ASSERT_TRUE_MESSAGE(repro::ejecutarEscenario(vectores424::ESCENARIOS[i], msg, sizeof(msg)), msg);
  }
}

#if defined(ESP_PLATFORM)
void test_azar_de_la_placa() {
  // esp_fill_random rellena: dos RndA seguidos no pueden ser iguales ni ceros (probabilidad despreciable)
  tt::FuenteAzarEsp32 azar;
  uint8_t a[16] = {0}, b[16] = {0}, ceros[16] = {0};
  azar.rellenar(a, 16);
  azar.rellenar(b, 16);
  TEST_ASSERT_TRUE(memcmp(a, b, 16) != 0);
  TEST_ASSERT_TRUE(memcmp(a, ceros, 16) != 0);
}
#endif

void test_tiempo_cobro() {
  // Cobro completo (9 APDU: ISOSelect, auth K1 x2, ReadData, auth K2 x2, WriteData, ReadData de verificación,
  // ReadData) con el canal falso: solo cuenta la criptografía del lado del lector
  const vectores424::Escenario *cobro = nullptr;
  for (size_t i = 0; i < vectores424::N_ESCENARIOS; i++)
    if (strcmp(vectores424::ESCENARIOS[i].nombre, "cobro") == 0) cobro = &vectores424::ESCENARIOS[i];
  TEST_ASSERT_NOT_NULL(cobro);
  TEST_ASSERT_EQUAL_UINT32(9, cobro->nTraza);

  repro::Medidas m;
  m.reloj = reloj;
  const uint32_t t0 = micros();
  msg[0] = 0;
  const bool bien = repro::ejecutarEscenario(*cobro, msg, sizeof(msg), &m);
  const uint32_t total = micros() - t0;
  TEST_ASSERT_TRUE_MESSAGE(bien, msg);
  TEST_ASSERT_EQUAL_UINT32(9, m.n);

  // Cripto antes de cada APDU = tiempo entre volver de la anterior y llamar a esta
  uint32_t previo = t0;
  for (size_t i = 0; i < m.n; i++) {
    snprintf(msg, sizeof(msg), "APDU %u: %u us de cripto", unsigned(i), unsigned(m.entrada[i] - previo));
    TEST_MESSAGE(msg);
    previo = m.salida[i];
  }
  snprintf(msg, sizeof(msg), "cobro completo: %u us en total (%u APDU)", unsigned(total), unsigned(m.n));
  TEST_MESSAGE(msg);
  TEST_ASSERT_LESS_THAN_UINT32(50000, total);
}

void setup() {
  delay(2000);
  UNITY_BEGIN();
  RUN_TEST(test_autenticacion_ev2);
  RUN_TEST(test_comandos_ev2);
  RUN_TEST(test_respuestas_ev2);
  RUN_TEST(test_relleno);
  RUN_TEST(test_truncado_mac);
  RUN_TEST(test_escenarios);
#if defined(ESP_PLATFORM)
  RUN_TEST(test_azar_de_la_placa);
#endif
  RUN_TEST(test_tiempo_cobro);
  UNITY_END();
}

void loop() {}
