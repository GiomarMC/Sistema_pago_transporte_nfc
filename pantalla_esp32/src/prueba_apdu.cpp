/*
 * Prueba manual de transmitir() (APDU ISO 7816 sobre ISO 14443-4) con el PN532 (#41, M1-07).
 *
 * Cargar:  pio run -e prueba_apdu -t upload      Ver resultados:  pio device monitor
 *
 * Con cada tarjeta que se acerque imprime UID, SAK y ATS. Si es ISO 14443-4 (SAK con el bit 0x20:
 * NTAG 424 DNA, tarjeta bancaria) envía 20 veces dos SELECT y muestra solo el SW, la longitud de la
 * respuesta y el tiempo; nunca el contenido (una tarjeta bancaria puede traer datos personales).
 * Si no lo es (NTAG215), comprueba que transmitir() devuelve false.
 *
 * Cableado: el mismo PN532 del validador (SDA->P21, SCL->P22, IRQ->P32, interruptor en I2C).
 */

#include <Arduino.h>
#include <LectorPN532.h>
#include <Wire.h>

namespace {

constexpr uint8_t PIN_SDA = 21, PIN_SCL = 22;
LectorPN532 lector(Wire1, PIN_SDA, PIN_SCL, 32);

constexpr int REPETICIONES = 20;

// SELECT público del directorio de pago (PPSE "2PAY.SYS.DDF01"): lo envía cualquier datáfono al empezar
const uint8_t SELECT_PPSE[] = {0x00, 0xA4, 0x04, 0x00, 0x0E, 0x32, 0x50, 0x41, 0x59, 0x2E, 0x53,
                               0x59, 0x53, 0x2E, 0x44, 0x44, 0x46, 0x30, 0x31, 0x00};
// SELECT del DF de la NTAG 424 DNA
const uint8_t SELECT_424[] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01, 0x00};

void imprimirHex(const uint8_t *d, size_t n) {
  for (size_t i = 0; i < n; i++) Serial.printf("%02X ", d[i]);
}

void probar(const char *nombre, const uint8_t *apdu, size_t len) {
  uint32_t minimo = 0xFFFFFFFF, maximo = 0, suma = 0;
  int correctas = 0;
  Serial.printf("--- %s (%u bytes) x%d\n", nombre, (unsigned)len, REPETICIONES);
  for (int i = 1; i <= REPETICIONES; i++) {
    uint8_t resp[96];
    size_t n = sizeof(resp);
    const uint32_t t0 = micros();
    const bool ok = lector.transmitir(apdu, len, resp, n);
    const uint32_t dt = micros() - t0;
    if (!ok || n < 2) {
      Serial.printf("%2d: fallo (%u us)\n", i, (unsigned)dt);
      if (!lector.conectado()) break;
      continue;
    }
    correctas++;
    suma += dt;
    minimo = min(minimo, dt);
    maximo = max(maximo, dt);
    Serial.printf("%2d: SW=%02X%02X, respuesta %u bytes, %u us\n", i, resp[n - 2], resp[n - 1], (unsigned)n,
                  (unsigned)dt);
  }
  if (correctas) {
    Serial.printf("    %d/%d correctas; tiempo min/media/max = %u/%u/%u us\n", correctas, REPETICIONES,
                  (unsigned)minimo, (unsigned)(suma / correctas), (unsigned)maximo);
  } else {
    Serial.printf("    0/%d correctas\n", REPETICIONES);
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("\nPrueba de APDU (transmitir) con el PN532");
}

void loop() {
  if (!lector.conectado() && !lector.iniciar()) {
    Serial.println("PN532 sin respuesta; reintentando...");
    delay(1000);
    return;
  }
  uint8_t uid[10];
  size_t lenUid = 0;
  if (!lector.esperarTarjeta(500, uid, lenUid)) return;

  Serial.print("\nTarjeta, UID: ");
  imprimirHex(uid, lenUid);
  Serial.printf("\nSAK: %02X\n", lector.sak());
  size_t lenAts = 0;
  const uint8_t *ats = lector.ats(lenAts);
  Serial.print("ATS: ");
  if (lenAts) imprimirHex(ats, lenAts);
  else Serial.print("(ninguno)");
  Serial.println();

  if ((lector.sak() & 0x20) == 0) {
    uint8_t resp[16];
    size_t n = sizeof(resp);
    const bool rechazada = !lector.transmitir(SELECT_PPSE, sizeof(SELECT_PPSE), resp, n);
    Serial.printf("No es ISO 14443-4 (p. ej. NTAG215): transmitir() no aplica; devuelve false: %s\n",
                  rechazada ? "SI (correcto)" : "NO (error)");
  } else {
    probar("SELECT PPSE", SELECT_PPSE, sizeof(SELECT_PPSE));
    probar("SELECT DF NTAG 424", SELECT_424, sizeof(SELECT_424));
  }

  Serial.println("Retira la tarjeta...");
  while (!lector.retirada(500)) {
  }
  Serial.println("Tarjeta retirada.");
}
