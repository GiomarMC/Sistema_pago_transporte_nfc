// M1-07 (#41): controlador de la NTAG 424 DNA en el ordenador. Reproduce las trazas APDU del simulador de Python
// (docs/contratos/vectores_424.json -> test/test_tarjeta424/vectores.h) con la misma lógica que la prueba de la placa
// (test/test_tarjeta424/reproducir.h). No sustituye a esa prueba: el mbedtls del ordenador no es el del núcleo ESP32.
#include <stdio.h>

#include "reproducir.h"

namespace {

int fallos = 0;
char msg[400];

void grupo(bool bien, const char *nombre) {
  if (!bien) {
    fprintf(stderr, "FALLA %s: %s\n", nombre, msg);
    fallos++;
  }
}

}  // namespace

int main() {
  msg[0] = 0;
  grupo(repro::probarAutenticacion(msg, sizeof(msg)), "autenticación EV2 (AN12196 tabla 14)");
  grupo(repro::probarComandos(msg, sizeof(msg)), "comandos EV2");
  grupo(repro::probarRespuestas(msg, sizeof(msg)), "respuestas EV2");
  grupo(repro::probarRelleno(msg, sizeof(msg)), "relleno");
  grupo(repro::probarTruncado(msg, sizeof(msg)), "truncado de MAC");

  size_t apdu = 0;
  for (size_t i = 0; i < vectores424::N_ESCENARIOS; i++) {
    msg[0] = 0;
    grupo(repro::ejecutarEscenario(vectores424::ESCENARIOS[i], msg, sizeof(msg)), vectores424::ESCENARIOS[i].nombre);
    apdu += vectores424::ESCENARIOS[i].nTraza;
  }

  if (fallos) {
    fprintf(stderr, "%d grupos con fallos\n", fallos);
    return 1;
  }
  printf("test_tarjeta424: OK (primitivas EV2 y %u escenarios, %u APDU)\n", unsigned(vectores424::N_ESCENARIOS),
         unsigned(apdu));
  return 0;
}
