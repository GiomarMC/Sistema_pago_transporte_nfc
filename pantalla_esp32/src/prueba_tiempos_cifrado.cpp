/*
 * Banco de tiempos de la microSD cifrada: cuánto cuesta cifrar y autenticar lo que guarda el almacenamiento, frente a lo
 * mismo en claro. Mide, en la placa y con la tarjeta de verdad:
 *   - escribir 64 B en eventos.bin abierto (+ vaciar), en claro y cifrado (y el cifrado sin vaciar: solo la caché)
 *   - reescribir una ranura de estado.ab (ArchivoRanuras, 600 B)
 *   - reescribir ultima_op: texto entero en claro (como antes), texto entero cifrado y un registro (UltimasOperaciones)
 *   - leer 512 B al azar de un archivo de 256 KB (una consulta de lista_negra), en claro y cifrado
 *   - el coste puro de cifrar + etiqueta + descifrar un bloque (sin tarjeta)
 *   - la memoria que cuesta tener 6 archivos abiertos (los del Almacen), en claro y cifrados
 *
 *   pio run -e prueba_tiempos_cifrado -t upload && pio device monitor
 *
 * Trabaja solo en la carpeta /banco_sd (la crea y la borra al final); no toca los archivos del validador. Cada medida
 * se repite REPETICIONES veces y se da el mínimo, la mediana y el máximo en ms.
 */
#include <Arduino.h>
#include <SD.h>
#include <SPI.h>
#include <esp_system.h>

#include <algorithm>
#include <vector>

#include <ArchivoRanuras.h>
#include <ArchivosSD.h>
#include <SistemaArchivosCifrado.h>
#include <UltimasOperaciones.h>

namespace {

constexpr int8_t SD_SCK = 14, SD_MOSI = 13, SD_MISO = 27, SD_CS = 26;
constexpr int REPETICIONES = 24;
constexpr size_t TAM_LISTA = 256 * 1024;
SPIClass spiSD(HSPI);
uint8_t datos[1024];

struct Medida {
  const char *nombre;
  std::vector<uint32_t> us;
};
std::vector<Medida> medidas;

template <typename F>
bool medir(const char *nombre, F f) {
  const uint32_t t0 = micros();
  const bool ok = f();
  const uint32_t dt = micros() - t0;
  Medida *m = nullptr;
  for (auto &x : medidas)
    if (!strcmp(x.nombre, nombre)) m = &x;
  if (!m) {
    medidas.push_back({nombre, {}});
    m = &medidas.back();
  }
  m->us.push_back(dt);
  if (!ok) Serial.printf("  FALLÓ: %s\n", nombre);
  return ok;
}

void informe() {
  Serial.println("\n# operación                                          mín    mediana   máx   (ms, n)");
  for (auto &m : medidas) {
    std::vector<uint32_t> v = m.us;
    std::sort(v.begin(), v.end());
    Serial.printf("# %-50s %7.2f %7.2f %7.2f  (%u)\n", m.nombre, v.front() / 1000.0, v[v.size() / 2] / 1000.0,
                  v.back() / 1000.0, (unsigned)v.size());
  }
}

void abrirSD() {
  spiSD.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  uint32_t hz = 20000000;
  if (!SD.begin(SD_CS, spiSD, hz, "/sd", 8)) {
    hz = 4000000;
    SD.end();
    spiSD.end();
    spiSD.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
    if (!SD.begin(SD_CS, spiSD, hz, "/sd", 8)) {
      Serial.println("ERROR: la microSD no monta");
      for (;;) delay(1000);
    }
  }
  Serial.printf("microSD montada a %lu MHz\n", (unsigned long)(hz / 1000000));
}

void azar(uint8_t *d, size_t n) { esp_fill_random(d, n); }
void avisos(const char *t) { Serial.println(t); }

// Crea eventos.bin como lo hace ColaEventos (ABRIR y luego EDITAR) y escribe 64 B + vaciar
void eventos(SistemaArchivos &fs, const char *ruta, const char *etiqueta, bool vaciar) {
  fs.borrar(ruta);
  { auto c = fs.abrir(ruta, Modo::ABRIR); }
  auto a = fs.abrir(ruta, Modo::EDITAR);
  if (!a) {
    Serial.printf("  FALLÓ abrir %s\n", ruta);
    return;
  }
  char nombre[64];
  snprintf(nombre, sizeof(nombre), "eventos %s: escribir 64 B%s", etiqueta, vaciar ? " + vaciar" : " (solo caché, sin vaciar)");
  static char nombres[6][64];
  static int n = 0;
  strcpy(nombres[n], nombre);
  const char *fijo = nombres[n++];
  for (int i = 0; i < REPETICIONES * 8; i++) {  // 8 registros por bloque: se ve el coste de cambiar de bloque
    medir(fijo, [&] { return a->escribirEn(size_t(i) * 64, datos, 64) && (!vaciar || a->vaciar()); });
  }
}

void ranuras(SistemaArchivos &fs, const char *base, const char *etiqueta) {
  static char nombres[4][64];
  static int n = 0;
  snprintf(nombres[n], sizeof(nombres[n]), "estado.ab %s: ArchivoRanuras::guardar 600 B", etiqueta);
  const char *fijo = nombres[n++];
  char ruta[40];
  snprintf(ruta, sizeof(ruta), "%s.ab", base);
  fs.borrar(ruta);
  ArchivoRanuras r(fs, ruta, "EST2");
  std::vector<uint8_t> c;
  r.cargar(c, 4096);
  r.guardar(datos, 600);  // crea
  for (int i = 0; i < REPETICIONES; i++) {
    datos[0] = i;
    medir(fijo, [&] { return r.guardar(datos, 600); });
  }
}

// Como Almacen::guardarUltimasOperaciones() de antes: el texto entero, de 200 tarjetas, abriendo y cerrando el archivo
String textoUltimasOp() {
  String t;
  for (int i = 0; i < 200; i++) t += String(1000 + i) + " " + String(i * 3) + "\n";
  return t;
}

void ultimaOp(SistemaArchivos &capa, SistemaArchivos &capaBanco) {
  const String texto = textoUltimasOp();
  for (int i = 0; i < REPETICIONES; i++) {
    medir("ultima_op en claro: texto entero (FILE_WRITE + cerrar)", [&] {
      File f = SD.open("/banco_sd/uop.txt", FILE_WRITE);
      if (!f) return false;
      const bool ok = f.print(texto) == texto.length();
      f.close();
      return ok;
    });
  }
  for (int i = 0; i < REPETICIONES; i++) {
    medir("ultima_op cifrado: texto entero (NUEVO + vaciar)", [&] {
      auto f = capa.abrir("/banco_sd/uop_c.txt", Modo::NUEVO);
      return f && f->agregar(texto.c_str(), texto.length()) && f->vaciar();
    });
  }
  UltimasOperaciones u(capaBanco);  // su archivo va en la raíz de su sistema de archivos: aquí, /banco_sd
  capaBanco.borrar(UltimasOperaciones::ARCHIVO);
  u.iniciar();
  for (int i = 0; i < 200; i++) u.fijar(1000 + i, i);
  for (int i = 0; i < REPETICIONES; i++) {
    medir("ultima_op cifrado: UltimasOperaciones::fijar (un registro)", [&] { return u.fijar(1000 + i * 7 % 200, 500 + i); });
  }
  u.soltar();
}

void lista(SistemaArchivos &claro, SistemaArchivos &capa) {
  {  // el archivo en claro, de 256 KB
    auto a = claro.abrir("/banco_sd/ln.bin", Modo::NUEVO);
    for (size_t pos = 0; pos < TAM_LISTA; pos += sizeof(datos)) a->agregar(datos, sizeof(datos));
    a->vaciar();
  }
  {
    auto a = capa.abrir("/banco_sd/ln_c.bin", Modo::NUEVO);  // "lista_negra" no: el nombre no importa aquí
    for (size_t pos = 0; pos < TAM_LISTA; pos += sizeof(datos)) a->agregar(datos, sizeof(datos));
    a->vaciar();
  }
  auto a = claro.abrir("/banco_sd/ln.bin", Modo::LECTURA);
  auto c = capa.abrir("/banco_sd/ln_c.bin", Modo::LECTURA);
  if (!a || !c) {
    Serial.println("  FALLÓ abrir las listas");
    return;
  }
  uint8_t b[512];
  uint32_t x = 12345;
  for (int i = 0; i < REPETICIONES * 2; i++) {
    x = x * 1664525u + 1013904223u;
    const size_t pos = (x >> 8) % (TAM_LISTA - 600);
    medir("lista_negra en claro: leer 512 B al azar", [&] { return a->leerEn(pos, b, 512); });
    medir("lista_negra cifrada: leer 512 B al azar (cruza 2 bloques)", [&] { return c->leerEn(pos, b, 512); });
  }
}

void puro(SistemaArchivosCifrado &capa) {
  uint8_t b[SistemaArchivosCifrado::TAM_BLOQUE];
  memset(b, 1, sizeof(b));
  for (int i = 0; i < REPETICIONES; i++) {
    medir("cifrar + etiqueta + descifrar un bloque, x100 (sin tarjeta)", [&] {
      for (int k = 0; k < 100; k++) capa.costePuro(b);
      return true;
    });
  }
  const auto &m = medidas.back();
  std::vector<uint32_t> v = m.us;
  std::sort(v.begin(), v.end());
  Serial.printf("# un bloque: %.1f us (cifrar + etiqueta + descifrar)\n", v[v.size() / 2] / 100.0);
}

// Memoria: seis archivos abiertos a la vez, como los del Almacen
void memoria(SistemaArchivos &fs, const char *etiqueta) {
  const uint32_t antes = ESP.getFreeHeap(), bloqueAntes = ESP.getMaxAllocHeap();
  {
    std::vector<std::unique_ptr<Archivo>> abiertos;
    char ruta[40];
    for (int i = 0; i < 6; i++) {
      snprintf(ruta, sizeof(ruta), "/banco_sd/m%d.bin", i);
      { auto c = fs.abrir(ruta, Modo::ABRIR); }
      abiertos.push_back(fs.abrir(ruta, Modo::EDITAR));
      if (abiertos.back()) {
        abiertos.back()->escribirEn(0, datos, 64);
        abiertos.back()->vaciar();
        uint8_t t[8];
        abiertos.back()->leerEn(0, t, 8);
      }
    }
    Serial.printf("# memoria con 6 archivos abiertos (%s): montón libre %lu -> %lu (%ld B por archivo), bloque mayor %lu -> %lu\n",
                  etiqueta, (unsigned long)antes, (unsigned long)ESP.getFreeHeap(),
                  ((long)antes - (long)ESP.getFreeHeap()) / 6, (unsigned long)bloqueAntes, (unsigned long)ESP.getMaxAllocHeap());
  }
  for (int i = 0; i < 6; i++) {
    char ruta[40];
    snprintf(ruta, sizeof(ruta), "/banco_sd/m%d.bin", i);
    fs.borrar(ruta);
  }
}

void limpiar() {
  File dir = SD.open("/banco_sd");
  if (dir) {
    std::vector<String> nombres;
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) nombres.push_back(String("/banco_sd/") + f.name());
    dir.close();
    for (auto &n : nombres) SD.remove(n);
    SD.rmdir("/banco_sd");
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(500);
  for (size_t i = 0; i < sizeof(datos); i++) datos[i] = i * 7;
  abrirSD();
  limpiar();
  SD.mkdir("/banco_sd");

  ArchivosSD claro("", false);    // como el Almacen de antes: File con búfer de 512 B
  ArchivosSD directo("", true);   // descriptores POSIX sin búfer, debajo de la capa
  SistemaArchivosCifrado capa(directo, azar, avisos);
  ArchivosSD directoBanco("/banco_sd", true);  // para UltimasOperaciones, que usa un nombre fijo en la raíz
  SistemaArchivosCifrado capaBanco(directoBanco, azar, avisos);
  uint8_t k[32];
  esp_fill_random(k, sizeof(k));
  capa.iniciar(k);
  capaBanco.iniciar(k);

  Serial.println("\nEn claro y cifrado, con la tarjeta de verdad (eventos: cada 8 registros se cambia de bloque):");
  eventos(claro, "/banco_sd/ev_claro.bin", "en claro", true);
  eventos(capa, "/banco_sd/ev_cifr.bin", "cifrado", true);
  eventos(capa, "/banco_sd/ev_cifr2.bin", "cifrado", false);
  ranuras(claro, "/banco_sd/es_claro", "en claro");
  ranuras(capa, "/banco_sd/es_cifr", "cifrado");
  ultimaOp(capa, capaBanco);
  lista(claro, capa);
  puro(capa);
  informe();
  memoria(claro, "en claro");
  memoria(capa, "cifrado");
  limpiar();
  Serial.println("\nlisto");
}

void loop() { delay(1000); }
