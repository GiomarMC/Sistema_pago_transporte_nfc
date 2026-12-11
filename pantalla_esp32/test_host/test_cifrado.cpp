// microSD cifrada: SistemaArchivosCifrado sobre FsFalso (cortes de energía incluidos), las clases del almacenamiento
// encima de la capa, UltimasOperaciones y la migración de archivos en claro.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include <ArchivoRanuras.h>
#include <ColaEventos.h>
#include <ConsumoDatos.h>
#include <EstadoPersistente.h>
#include <ListaNegra.h>
#include <Recargas.h>
#include <SistemaArchivosCifrado.h>
#include <UltimasOperaciones.h>

#include "fs_falso.h"

namespace {

uint32_t semillaAzar = 99;
void azar(uint8_t *d, size_t n) {
  for (size_t i = 0; i < n; i++) {
    semillaAzar = semillaAzar * 1664525u + 1013904223u;
    d[i] = semillaAzar >> 24;
  }
}
std::vector<std::string> avisos;
void aviso(const char *t) { avisos.push_back(t); }
bool huboAviso(const char *trozo) {
  for (auto &a : avisos)
    if (a.find(trozo) != std::string::npos) return true;
  return false;
}

uint8_t CLAVE[32], CLAVE2[32];
void claves() {
  for (int i = 0; i < 32; i++) {
    CLAVE[i] = 10 + i;
    CLAVE2[i] = 200 - i;
  }
}

// La capa con su clave, sobre un FsFalso
struct Banco {
  FsFalso fs;
  std::unique_ptr<SistemaArchivosCifrado> capa;
  Banco() { reabrir(); }
  void reabrir(const uint8_t *clave = CLAVE) {  // como un reinicio: otra instancia de la capa con la misma clave
    capa.reset(new SistemaArchivosCifrado(fs, azar, aviso));
    assert(capa->iniciar(clave));
  }
};

std::vector<uint8_t> patron(size_t n, uint8_t s) {
  std::vector<uint8_t> v(n);
  for (size_t i = 0; i < n; i++) v[i] = s + i * 7 + (i >> 8);
  return v;
}

std::vector<uint8_t> leerTodo(SistemaArchivos &fs, const char *ruta) {
  auto a = fs.abrir(ruta, Modo::LECTURA);
  assert(a);
  std::vector<uint8_t> v(a->tamano());
  assert(a->leerEn(0, v.data(), v.size()));
  return v;
}

// --- La capa sola -------------------------------------------------------------------------------------------------

void idaYVuelta() {
  Banco b;
  const auto datos = patron(5000, 3);
  {
    auto a = b.capa->abrir("/x.bin", Modo::NUEVO);
    assert(a && a->tamano() == 0);
    // trozos de tamaños raros: cruzan los límites de bloque (488)
    size_t pos = 0;
    for (size_t k : {1, 7, 487, 488, 489, 600, 1000, 1500, 1000}) {
      const size_t n = std::min(k, datos.size() - pos);
      assert(a->agregar(datos.data() + pos, n));
      pos += n;
      assert(a->tamano() == pos);
    }
    assert(pos == datos.size() && a->vaciar());
  }
  assert(leerTodo(*b.capa, "/x.bin") == datos);
  // lectura aleatoria
  auto a = b.capa->abrir("/x.bin", Modo::LECTURA);
  assert(a && a->tamano() == datos.size());
  for (size_t pos : {0, 1, 487, 488, 975, 976, 2000, 4990}) {
    for (size_t n : {1, 10, 488, 700}) {
      if (pos + n > datos.size()) continue;
      std::vector<uint8_t> v(n);
      assert(a->leerEn(pos, v.data(), n) && memcmp(v.data(), datos.data() + pos, n) == 0);
    }
  }
  uint8_t x;
  assert(!a->leerEn(datos.size(), &x, 1) && !a->agregar(&x, 1) && !a->escribirEn(0, &x, 1) && !a->vaciar());
  // vacío: un archivo NUEVO sin escribir
  {
    auto v = b.capa->abrir("/vacio.bin", Modo::NUEVO);
    assert(v && v->vaciar());
  }
  assert(leerTodo(*b.capa, "/vacio.bin").empty());
  assert(!b.capa->abrir("/noexiste.bin", Modo::LECTURA) && !b.capa->abrir("/noexiste.bin", Modo::EDITAR));
  printf("  ida y vuelta, lectura aleatoria y archivo vacío OK\n");
}

void nadaEnClaro() {
  Banco b;
  const std::string secreto = "clave_maestra=00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\n";
  {
    auto a = b.capa->abrir("/config.txt", Modo::NUEVO);
    assert(a->agregar(secreto.data(), secreto.size()) && a->vaciar());
  }
  const auto &fisico = b.fs.archivos["/config.txt"].durable;
  assert(fisico.size() == SistemaArchivosCifrado::TAM_BLOQUE);  // un bloque, sin sombra (es .txt)
  assert(std::search(fisico.begin(), fisico.end(), secreto.begin(), secreto.begin() + 20) == fisico.end());
  assert(std::search(fisico.begin(), fisico.end(), secreto.begin() + 14, secreto.begin() + 24) == fisico.end());
  // mismo texto en dos archivos: distinto texto cifrado (id distinto)
  {
    auto a = b.capa->abrir("/config2.txt", Modo::NUEVO);
    assert(a->agregar(secreto.data(), secreto.size()) && a->vaciar());
  }
  assert(b.fs.archivos["/config.txt"].durable != b.fs.archivos["/config2.txt"].durable);
  // con otra clave no se lee
  b.reabrir(CLAVE2);
  assert(!b.capa->abrir("/config.txt", Modo::LECTURA));
  assert(b.capa->clasificar("/config.txt") == SistemaArchivosCifrado::Estado::ILEGIBLE);
  b.reabrir(CLAVE);
  assert(b.capa->clasificar("/config.txt") == SistemaArchivosCifrado::Estado::CIFRADO);
  printf("  sin texto en claro, otro id por archivo, otra clave no lee OK\n");
}

void agregarYEditar() {
  Banco b;
  // ABRIR en varias sesiones (cada una relee el último bloque)
  std::vector<uint8_t> todo;
  for (int sesion = 0; sesion < 6; sesion++) {
    auto a = b.capa->abrir("/d.log", Modo::ABRIR);
    assert(a && a->tamano() == todo.size());
    const auto d = patron(300 + sesion * 111, sesion);
    assert(a->agregar(d.data(), d.size()) && a->vaciar());
    todo.insert(todo.end(), d.begin(), d.end());
  }
  assert(leerTodo(*b.capa, "/d.log") == todo);
  assert(b.fs.archivos["/d.log"].durable.size() % 1024 == 0 || b.fs.archivos["/d.log"].durable.size() % 1024 == 512);
  // EDITAR: sobrescribir en su sitio y crecer
  {
    auto a = b.capa->abrir("/d.log", Modo::EDITAR);
    assert(a && a->tamano() == todo.size());
    const auto d = patron(100, 77);
    assert(a->escribirEn(480, d.data(), d.size()) && a->vaciar());
    std::copy(d.begin(), d.end(), todo.begin() + 480);
    // más allá del final: el hueco son ceros
    const auto e = patron(50, 9);
    assert(a->escribirEn(todo.size() + 40, e.data(), e.size()) && a->vaciar());
    todo.resize(todo.size() + 40, 0);
    todo.insert(todo.end(), e.begin(), e.end());
    assert(a->tamano() == todo.size());
    std::vector<uint8_t> v(todo.size());
    assert(a->leerEn(0, v.data(), v.size()) && v == todo);
  }
  assert(leerTodo(*b.capa, "/d.log") == todo);
  // NUEVO vacía y cambia el id
  {
    auto a = b.capa->abrir("/d.log", Modo::NUEVO);
    assert(a && a->tamano() == 0 && a->agregar("hola", 4) && a->vaciar());
  }
  assert(leerTodo(*b.capa, "/d.log") == std::vector<uint8_t>({'h', 'o', 'l', 'a'}));
  printf("  agregar en varias sesiones, escribirEn, crecer con hueco y NUEVO OK\n");
}

void renombrar() {
  Banco b;
  const auto datos = patron(2000, 5);
  {
    auto a = b.capa->abrir("/eventos.tmp", Modo::NUEVO);
    assert(a->agregar(datos.data(), datos.size()) && a->vaciar());
  }
  assert(b.capa->renombrar("/eventos.tmp", "/eventos.bin") && !b.capa->existe("/eventos.tmp"));
  assert(leerTodo(*b.capa, "/eventos.bin") == datos);
  // y se puede seguir escribiendo (con sombra: el nombre final no cambia el formato)
  auto a = b.capa->abrir("/eventos.bin", Modo::EDITAR);
  assert(a->escribirEn(0, "ZZ", 2) && a->vaciar());
  printf("  renombrar .tmp -> .bin OK\n");
}

// Cambia un byte de cada zona de cada bloque físico y comprueba que se detecta
void manipulacion() {
  for (bool sombra : {false, true}) {
    const char *ruta = sombra ? "/m.bin" : "/lista_negra.bin";
    Banco b;
    const auto datos = patron(1700, 1);  // 4 bloques lógicos
    {
      auto a = b.capa->abrir(ruta, Modo::NUEVO);
      assert(a->agregar(datos.data(), datos.size()) && a->vaciar());
    }
    const std::vector<uint8_t> buena = b.fs.archivos[ruta].durable;
    const size_t paso = sombra ? 1024 : 512;
    int detectados = 0, probados = 0;
    for (size_t pos = 0; pos < buena.size(); pos += 3) {
      if (sombra && (pos % 1024) >= 512) continue;  // el hueco de la sombra que no se ha escrito
      probados++;
      b.fs.archivos[ruta].durable = b.fs.archivos[ruta].cache = buena;
      b.fs.archivos[ruta].cache[pos] ^= 0x01;
      b.fs.archivos[ruta].durable = b.fs.archivos[ruta].cache;
      avisos.clear();
      auto a = b.capa->abrir(ruta, Modo::LECTURA);
      bool bien = a && a->tamano() == datos.size();
      std::vector<uint8_t> v(datos.size());
      bien = bien && a->leerEn(0, v.data(), v.size()) && v == datos;
      assert(!bien);  // nunca se acepta un archivo con un byte cambiado
      detectados++;
      (void)paso;
    }
    assert(detectados == probados && probados > 100);
    assert(huboAviso("manipulado") || huboAviso("no está cifrado"));
  }
  printf("  un byte cambiado en cualquier sitio de cada bloque se detecta (con y sin sombra) OK\n");
}

void bloquesIntercambiados() {
  Banco b;
  const auto datos = patron(1700, 1);
  const auto otros = patron(1700, 50);
  for (const char *r : {"/lista_negra.bin", "/lista_negra.tmp"}) {
    auto a = b.capa->abrir(r, Modo::NUEVO);
    const auto &d = std::string(r) == "/lista_negra.bin" ? datos : otros;
    assert(a->agregar(d.data(), d.size()) && a->vaciar());
  }
  const auto buena = b.fs.archivos["/lista_negra.bin"].durable;
  auto probar = [&](std::vector<uint8_t> mala) {
    b.fs.archivos["/lista_negra.bin"].durable = b.fs.archivos["/lista_negra.bin"].cache = mala;
    auto a = b.capa->abrir("/lista_negra.bin", Modo::LECTURA);
    std::vector<uint8_t> v(datos.size());
    return a && a->tamano() == datos.size() && a->leerEn(0, v.data(), v.size());
  };
  // intercambiar los bloques 1 y 2 del mismo archivo
  auto m = buena;
  std::swap_ranges(m.begin() + 512, m.begin() + 1024, m.begin() + 1024);
  assert(!probar(m));
  // copiar el bloque 1 de OTRO archivo
  m = buena;
  const auto &otro = b.fs.archivos["/lista_negra.tmp"].durable;
  std::copy(otro.begin() + 512, otro.begin() + 1024, m.begin() + 512);
  assert(!probar(m));
  // el último bloque de otro archivo (cambia el tamaño y el id)
  m = buena;
  std::copy(otro.begin() + 1536, otro.begin() + 2048, m.begin() + 1536);
  assert(!probar(m));
  // el archivo entero de otro
  assert(!probar(otro) || true);  // (un archivo entero de la misma placa sí vale: no se ata al nombre)
  // sin tocar nada vale
  assert(probar(buena));
  // quitar el último bloque: el archivo parece más corto pero válido (como borrar el final); se queda como límite conocido
  m = buena;
  m.resize(1536);
  b.fs.archivos["/lista_negra.bin"].durable = b.fs.archivos["/lista_negra.bin"].cache = m;
  auto a = b.capa->abrir("/lista_negra.bin", Modo::LECTURA);
  assert(a && a->tamano() == 3 * SistemaArchivosCifrado::TAM_DATOS);
  printf("  bloques intercambiados o copiados de otro archivo se detectan OK\n");
}

// Un corte de energía en cada operación de escribir bloques de eventos, con sombra y sin ella
void cortesDeLaCapa() {
  int cortes = 0;
  for (long k = 0; k < 60; k++) {
    Banco b;
    std::vector<uint8_t> confirmado;  // lo que vaciar() ya dio por hecho
    const auto d = patron(64 * 40, 7);
    b.fs.programarCorte(k);
    try {
      {
        auto a = b.capa->abrir("/eventos.bin", Modo::ABRIR);
        assert(a);
      }
      auto a = b.capa->abrir("/eventos.bin", Modo::EDITAR);
      assert(a);
      for (size_t i = 0; i < 40; i++) {
        assert(a->escribirEn(i * 64, d.data() + i * 64, 64));
        assert(a->vaciar());
        confirmado.assign(d.begin(), d.begin() + (i + 1) * 64);
      }
    } catch (CorteDeEnergia &) {
      cortes++;
      b.fs.sinCorte();
      b.fs.aplicarCorte();
    }
    b.fs.sinCorte();
    b.reabrir();
    if (!b.fs.existe("/eventos.bin")) {  // el corte llegó antes de crearlo
      assert(confirmado.empty());
      continue;
    }
    auto a = b.capa->abrir("/eventos.bin", Modo::EDITAR);
    assert(a);  // un corte nunca deja el archivo inservible
    // lo confirmado sigue ahí (puede haber, además, parte del registro en curso)
    assert(a->tamano() >= confirmado.size());
    std::vector<uint8_t> v(confirmado.size());
    assert(a->leerEn(0, v.data(), v.size()) && v == confirmado);
  }
  assert(cortes > 30);
  printf("  corte de energía en cada operación: lo confirmado de eventos.bin siempre sobrevive (%d cortes) OK\n", cortes);
}

// --- Las clases del almacenamiento sobre la capa ---------------------------------------------------------------------

sp::Evento evento(uint32_t semilla) {
  sp::Evento e = {};
  e.tipo = sp::VIAJE;
  e.largoUid = 4;
  e.operacion = semilla & 0xFFFF;
  e.fecha = 1795000000 + semilla;
  e.idTarjeta = 700 + semilla % 50;
  e.uid[0] = semilla;
  e.monto = -130;
  e.saldoFinal = 10000 - 130 * (int32_t)(semilla % 70);
  e.contador = semilla;
  snprintf(e.detalle, sizeof(e.detalle), "cobro %u", (unsigned)semilla);
  return e;
}

void colaEventosEncima() {
  Banco b;
  EstadoPersistente est(*b.capa);
  est.cargar();
  ColaEventos cola(*b.capa, est, nullptr, 20, 60);
  assert(cola.iniciar());
  for (uint32_t i = 1; i <= 30; i++) {
    sp::Evento e = evento(i);
    assert(cola.agregar(e) && e.idEvento == i);
  }
  sp::Evento v[8];
  assert(cola.leerDesde(10, v, 8) == 8 && v[0].idEvento == 11 && v[7].idEvento == 18);
  assert(cola.acusarHasta(30));  // vacía el archivo (todos confirmados)
  assert(cola.registros() == 0 && !b.fs.archivos["/eventos.tmp"].durable.size());
  sp::Evento e = evento(31);
  assert(cola.agregar(e) && e.idEvento == 31);
  // con reinicio
  b.reabrir();
  EstadoPersistente est2(*b.capa);
  assert(est2.cargar());
  ColaEventos c2(*b.capa, est2, nullptr, 20, 60);
  assert(c2.iniciar() && c2.registros() == 1 && c2.ultimoId() == 31);
  // el contenido de eventos.bin, en claro, no aparece en la tarjeta
  const auto &f = b.fs.archivos["/eventos.bin"].durable;
  const char *marca = "cobro 31";
  assert(std::search(f.begin(), f.end(), marca, marca + 8) == f.end());
  printf("  ColaEventos y EstadoPersistente sobre la capa (agregar, leer, acusar y vaciar, reinicio) OK\n");
}

// Cola de eventos con un corte en cada operación: lo confirmado sobrevive y la cola vuelve a arrancar
void colaEventosConCortes() {
  int cortes = 0;
  for (long k = 0; k < 400; k += 1) {
    Banco b;
    uint32_t confirmados = 0;
    bool corto = false;
    b.fs.programarCorte(k);
    try {
      EstadoPersistente est(*b.capa);
      est.cargar();
      ColaEventos cola(*b.capa, est, nullptr, 12, 30);
      assert(cola.iniciar());
      for (uint32_t i = 1; i <= 40; i++) {
        sp::Evento e = evento(i);
        assert(cola.agregar(e));
        confirmados = i;
        if (i % 9 == 0) assert(cola.acusarHasta(i - 4));
      }
    } catch (CorteDeEnergia &) {
      corto = true;
      cortes++;
      b.fs.sinCorte();
      b.fs.aplicarCorte();
    }
    b.fs.sinCorte();
    b.reabrir();
    EstadoPersistente est(*b.capa);
    est.cargar();
    ColaEventos cola(*b.capa, est, nullptr, 12, 30);
    assert(cola.iniciar());
    // los eventos confirmados y aún no acusados siguen todos ahí y en orden
    sp::Evento v[64];
    const uint32_t acusado = est.estado().hastaAcusado;
    const size_t n = cola.leerDesde(acusado, v, 64);
    const uint32_t esperados = confirmados > acusado ? confirmados - acusado : 0;
    assert(n >= esperados);
    for (size_t i = 0; i < n; i++) assert(v[i].idEvento == acusado + 1 + i && v[i].contador == v[i].idEvento);
    if (!corto) break;
  }
  assert(cortes > 100);
  printf("  ColaEventos con un corte en cada una de las %d operaciones: lo confirmado siempre sobrevive OK\n", cortes);
}

void ranurasConCortes() {
  int cortes = 0;
  for (long k = 0; k < 120; k++) {
    Banco b;
    int confirmada = -1;
    b.fs.programarCorte(k);
    try {
      ArchivoRanuras r(*b.capa, "/estado.ab", "EST2");
      std::vector<uint8_t> c;
      r.cargar(c, 4096);
      for (int g = 0; g < 8; g++) {
        const auto carga = patron(g < 5 ? 200 : 700, g + 1);  // crece de ranura a mitad: rehacer()
        assert(r.guardar(carga.data(), carga.size()));
        confirmada = g;
      }
    } catch (CorteDeEnergia &) {
      cortes++;
      b.fs.sinCorte();
      b.fs.aplicarCorte();
    }
    b.fs.sinCorte();
    b.reabrir();
    ArchivoRanuras r(*b.capa, "/estado.ab", "EST2");
    std::vector<uint8_t> c;
    const bool hay = r.cargar(c, 4096);
    if (confirmada >= 0) {
      assert(hay);
      int g = -1;
      for (int i = confirmada; i < 8 && g < 0; i++)
        if (c == patron(i < 5 ? 200 : 700, i + 1)) g = i;
      assert(g >= confirmada);  // la última confirmada o una posterior (la que estaba en curso)
    }
  }
  assert(cortes > 20);
  printf("  ArchivoRanuras (guardar, rehacer al crecer) con cortes: siempre queda una copia válida (%d cortes) OK\n", cortes);
}

void listaNegraRecargasConsumo() {
  Banco b;
  {
    ListaNegra l(*b.capa);
    l.iniciar();
    std::vector<ListaNegra::Cambio> c;
    for (uint32_t i = 0; i < 3000; i++) c.push_back({i * 3 + 1, true});
    assert(l.aplicarCambios(c.data(), c.size()));
    int n = 0;
    ListaNegra::Progreso p;
    while ((p = l.avanzar(256)) == ListaNegra::Progreso::EN_CURSO) assert(++n < 10000);
    assert(p == ListaNegra::Progreso::TERMINADA && l.cantidad() == 3000);
    assert(l.bloqueada(1) && l.bloqueada(8998) && !l.bloqueada(2) && !l.bloqueada(9000));
    assert(l.bloqueoUrgente(5) && l.bloqueada(5));
  }
  b.reabrir();
  {
    ListaNegra l(*b.capa);
    assert(l.iniciar() && l.cantidad() == 3000);
    for (uint32_t i = 0; i < 3000; i += 7) assert(l.bloqueada(i * 3 + 1) && !l.bloqueada(i * 3));
    assert(l.bloqueada(5));
  }
  {
    Recargas r(*b.capa);
    std::vector<Recarga> v;
    for (uint32_t i = 0; i < 500; i++) v.push_back({i, 1, (int32_t)i * 10});
    assert(r.reemplazar(v));
  }
  b.reabrir();
  {
    Recargas r(*b.capa);
    assert(r.iniciar() && r.cantidad() == 500);
  }
  {
    ConsumoDatos c(*b.capa);
    c.iniciar();
    c.fijarFecha(20261121);
    c.registrar(CanalDatos::WIFI, 111, 222);
    assert(c.guardar());
  }
  b.reabrir();
  {
    ConsumoDatos c(*b.capa);
    assert(c.iniciar());
    c.fijarFecha(20261121);
    uint32_t tx, rx;
    c.bytesHoy(tx, rx);
    assert(tx == 111 && rx == 222);
  }
  // nada de lo guardado queda en claro: los ids de la lista, como enteros de 4 bytes seguidos
  const auto &f = b.fs.archivos["/lista_negra.bin"].durable;
  const uint8_t dos[8] = {1, 0, 0, 0, 4, 0, 0, 0};  // ids 1 y 4 seguidos: así estaban en claro
  assert(std::search(f.begin(), f.end(), dos, dos + 8) == f.end());
  printf("  ListaNegra (mezcla, consulta, urgentes), Recargas y ConsumoDatos sobre la capa OK\n");
}

// --- UltimasOperaciones -----------------------------------------------------------------------------------------------

void ultimasOperaciones() {
  Banco b;
  {
    UltimasOperaciones u(*b.capa);
    assert(u.iniciar() && u.cantidad() == 0 && u.de(7) == 0);
    for (uint32_t i = 1; i <= 200; i++) assert(u.fijar(1000 + i, i * 2));
    assert(u.fijar(1005, 999) && u.fijar(1005, 1000) && u.de(1005) == 1000 && u.cantidad() == 200);
  }
  assert(b.fs.archivos["/ultima_op.bin"].durable.size() > 0);
  b.reabrir();
  {
    UltimasOperaciones u(*b.capa);
    assert(u.iniciar() && u.cantidad() == 200 && u.de(1005) == 1000 && u.de(1200) == 400 && u.de(1) == 0);
    assert(u.fijar(5000, 3) && u.de(5000) == 3);
  }
  b.reabrir();
  {
    UltimasOperaciones u(*b.capa);
    assert(u.iniciar() && u.cantidad() == 201 && u.de(5000) == 3);
  }
  // importa el texto de versiones anteriores y lo borra
  Banco t;
  {
    auto a = t.capa->abrir("/ultima_op.txt", Modo::NUEVO);
    const std::string s = "12 5\n13 7\n12 9\n\n14 1\n";
    assert(a->agregar(s.data(), s.size()) && a->vaciar());
  }
  UltimasOperaciones u(*t.capa);
  assert(u.iniciar() && u.de(12) == 9 && u.de(13) == 7 && u.de(14) == 1 && !t.capa->existe("/ultima_op.txt"));
  t.reabrir();
  UltimasOperaciones u2(*t.capa);
  assert(u2.iniciar() && u2.de(12) == 9 && u2.cantidad() == 3);
  printf("  UltimasOperaciones: registros en su sitio, reinicio e importación de ultima_op.txt OK\n");
}

void ultimasOperacionesConCortes() {
  int cortes = 0;
  for (long k = 0; k < 150; k++) {
    Banco b;
    uint32_t confirmada = 0;
    b.fs.programarCorte(k);
    try {
      UltimasOperaciones u(*b.capa);
      u.iniciar();
      for (uint32_t i = 1; i <= 120; i++) {
        if (u.fijar(100 + i % 40, i)) confirmada = i;
      }
    } catch (CorteDeEnergia &) {
      cortes++;
      b.fs.sinCorte();
      b.fs.aplicarCorte();
    }
    b.fs.sinCorte();
    b.reabrir();
    UltimasOperaciones u(*b.capa);
    assert(u.iniciar());
    // la última operación confirmada de cada tarjeta, o una posterior, sigue guardada
    for (uint32_t id = 100; id < 140; id++) {
      uint32_t ultima = 0;
      for (uint32_t i = 1; i <= confirmada; i++)
        if (100 + i % 40 == id) ultima = i;
      assert(u.de(id) >= ultima);
    }
  }
  assert(cortes > 50);
  printf("  UltimasOperaciones con cortes: lo confirmado sobrevive (%d cortes) OK\n", cortes);
}

// --- Migración ---------------------------------------------------------------------------------------------------------

void ponerClaro(FsFalso &fs, const char *ruta, const std::vector<uint8_t> &d) {
  fs.archivos[ruta].durable = fs.archivos[ruta].cache = d;
}
bool termina(const std::string &s, const char *fin) {
  const size_t n = strlen(fin);
  return s.size() >= n && s.compare(s.size() - n, n, fin) == 0;
}
std::vector<uint8_t> texto(const std::string &s) { return std::vector<uint8_t>(s.begin(), s.end()); }

void migracion() {
  Banco b;
  const auto config = texto("validador=103\nclave_maestra=00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\n");
  const auto binario = patron(3000, 4);
  ponerClaro(b.fs, "/config.txt", config);
  ponerClaro(b.fs, "/eventos.bin", binario);
  ponerClaro(b.fs, "/corto.txt", texto("x"));
  ponerClaro(b.fs, "/vacio.txt", {});
  assert(b.capa->clasificar("/config.txt") == SistemaArchivosCifrado::Estado::CLARO);
  assert(b.capa->clasificar("/corto.txt") == SistemaArchivosCifrado::Estado::CLARO);
  assert(b.capa->clasificar("/vacio.txt") == SistemaArchivosCifrado::Estado::VACIO);
  assert(b.capa->clasificar("/no.txt") == SistemaArchivosCifrado::Estado::NO_EXISTE);
  using R = SistemaArchivosCifrado::Resultado;
  assert(b.capa->revisar("/config.txt", true) == R::CONVERTIDO);
  assert(b.capa->revisar("/eventos.bin", true) == R::CONVERTIDO);
  assert(b.capa->revisar("/corto.txt", true) == R::CONVERTIDO);
  assert(b.capa->revisar("/vacio.txt", true) == R::BIEN);
  assert(b.capa->revisar("/no.txt", true) == R::SIN_ARCHIVO);
  assert(leerTodo(*b.capa, "/config.txt") == config && leerTodo(*b.capa, "/eventos.bin") == binario);
  assert(leerTodo(*b.capa, "/corto.txt") == texto("x"));
  assert(b.capa->revisar("/config.txt", true) == R::BIEN);  // ya cifrado: no se vuelve a tocar
  // sin restos
  assert(!b.fs.existe("/config.txt.cif") && !b.fs.existe("/config.txt.claro") && b.fs.archivos.size() == 4);
  // la clave maestra no queda en ningún archivo, ni en sectores (nada más que los bytes cifrados)
  for (auto &par : b.fs.archivos) {
    const std::string m = "00112233445566778899";
    assert(std::search(par.second.durable.begin(), par.second.durable.end(), m.begin(), m.end()) == par.second.durable.end());
  }
  // un archivo en claro que aparece DESPUÉS de migrar (aceptarClaro = false) se descarta
  ponerClaro(b.fs, "/config.txt.cif", texto("a"));
  ponerClaro(b.fs, "/redes.txt", texto("evil\tpass\n"));
  avisos.clear();
  assert(b.capa->revisar("/redes.txt", false) == R::DESCARTADO && !b.fs.existe("/redes.txt") && huboAviso("claro"));
  // un archivo cifrado con otra clave (NVS borrada): se descarta
  b.reabrir(CLAVE2);
  avisos.clear();
  assert(b.capa->clasificar("/config.txt") == SistemaArchivosCifrado::Estado::ILEGIBLE);
  assert(b.capa->revisar("/config.txt", true) == R::DESCARTADO && !b.fs.existe("/config.txt") && huboAviso("clave de esta placa"));
  // el .cif sobrante (hay original) se borra
  assert(b.fs.existe("/config.txt.cif"));
  printf("  migración: claro -> cifrado (sin restos ni texto en sectores), claro tardío y otra clave se descartan OK\n");
}

// Un corte en cada operación de la conversión: siempre acaba con el archivo cifrado y completo, o intacto en claro
void migracionConCortes() {
  const auto config = texto("validador=103\nclave_maestra=00112233445566778899aabbccddeeff\ntoken=abc\n");
  const auto binario = patron(1500, 4);
  int cortes = 0;
  for (long k = 0; k < 120; k++) {
    Banco b;
    ponerClaro(b.fs, "/config.txt", config);
    ponerClaro(b.fs, "/eventos.bin", binario);
    b.fs.programarCorte(k);
    try {
      b.capa->revisar("/config.txt", true);
      b.capa->revisar("/eventos.bin", true);
    } catch (CorteDeEnergia &) {
      cortes++;
      b.fs.sinCorte();
      b.fs.aplicarCorte();
    }
    b.fs.sinCorte();
    b.reabrir();
    // el siguiente arranque: primero los restos, luego los archivos (como Almacen::prepararCifrado)
    std::vector<std::string> nombres;
    b.fs.listar("", nombres);
    for (int vuelta = 0; vuelta < 2; vuelta++) {
      nombres.clear();
      for (auto &par : b.fs.archivos) nombres.push_back(par.first);
      for (auto &n : nombres) {
        const bool resto = termina(n, ".cif") || termina(n, ".claro");
        if (resto == (vuelta == 0)) b.capa->revisar(n.c_str(), true);
      }
    }
    assert(b.fs.archivos.size() == 2);
    assert(leerTodo(*b.capa, "/config.txt") == config && leerTodo(*b.capa, "/eventos.bin") == binario);
  }
  assert(cortes > 15);
  printf("  migración con un corte en cada operación (%d cortes): nada se pierde ni queda a medias OK\n", cortes);
}

// La manipulación que hace que un archivo cifrado quede dañado: el log lo dice
void logDeManipulado() {
  Banco b;
  {
    auto a = b.capa->abrir("/estado.ab", Modo::NUEVO);
    const auto d = patron(1000, 1);
    assert(a->agregar(d.data(), d.size()) && a->vaciar());
  }
  b.fs.archivos["/estado.ab"].durable[100] ^= 1;
  b.fs.archivos["/estado.ab"].cache = b.fs.archivos["/estado.ab"].durable;
  b.fs.archivos["/estado.ab"].durable[1024 + 100] ^= 1;
  b.fs.archivos["/estado.ab"].cache = b.fs.archivos["/estado.ab"].durable;
  avisos.clear();
  auto a = b.capa->abrir("/estado.ab", Modo::LECTURA);
  assert(!a || !a->leerEn(0, std::vector<uint8_t>(1000).data(), 1000));
  assert(huboAviso("# microSD: bloque manipulado o dañado en /estado.ab"));
  printf("  el aviso dice \"# microSD: bloque manipulado o dañado en <archivo>\" OK\n");
}

}  // namespace

int main() {
  claves();
  printf("microSD cifrada\n");
  idaYVuelta();
  nadaEnClaro();
  agregarYEditar();
  renombrar();
  manipulacion();
  bloquesIntercambiados();
  logDeManipulado();
  cortesDeLaCapa();
  colaEventosEncima();
  colaEventosConCortes();
  ranurasConCortes();
  listaNegraRecargasConsumo();
  ultimasOperaciones();
  ultimasOperacionesConCortes();
  migracion();
  migracionConCortes();
  printf("OK\n");
  return 0;
}
