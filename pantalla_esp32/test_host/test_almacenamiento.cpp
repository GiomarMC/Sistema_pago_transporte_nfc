// M3-01 y M3-02: cola de eventos y estado persistente, con cortes de energía simulados.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include <ColaEventos.h>
#include <Crc32.h>
#include <EstadoPersistente.h>

#include "fs_falso.h"

namespace {

int incidencias = 0;
void alIncidencia(const char *) { incidencias++; }

sp::Evento evento(uint32_t semilla) {
  sp::Evento e = {};
  e.tipo = sp::VIAJE;
  e.largoUid = 4;
  e.operacion = semilla & 0xFFFF;
  e.fecha = 1795000000 + semilla;
  e.idTarjeta = 700 + semilla % 50;
  e.uid[0] = semilla;
  e.uid[1] = semilla >> 8;
  e.monto = -130;
  e.saldoFinal = 10000 - 130 * (int32_t)(semilla % 70);
  e.contador = semilla;
  snprintf(e.detalle, sizeof(e.detalle), "cobro %u", (unsigned)semilla);
  return e;
}

bool igual(const sp::Evento &a, const sp::Evento &b) {
  uint8_t x[sp::TAM_EVENTO], y[sp::TAM_EVENTO];
  return sp::eventoABytes(a, x) && sp::eventoABytes(b, y) && memcmp(x, y, sizeof(x)) == 0;
}

// --- CRC32 ---------------------------------------------------------------------------------

void crc() {
  assert(crc32("123456789", 9) == 0xCBF43926u);  // el valor de referencia del CRC-32 estándar
  assert(crc32("", 0) == 0);
}

// --- Estado persistente --------------------------------------------------------------------

void estadoBasico() {
  FsFalso fs;
  EstadoPersistente e(fs);
  assert(!e.cargar() && e.estado().siguienteId == 1 && e.estado().hastaAcusado == 0);  // validador nuevo

  assert(e.fijarSiguienteId(41) && e.fijarHastaAcusado(30) && e.fijarVersiones(7, 9));
  EstadoPersistente otro(fs);
  assert(otro.cargar());
  assert(otro.estado().siguienteId == 41 && otro.estado().hastaAcusado == 30 && otro.estado().versionListas == 7 &&
         otro.estado().versionTarifas == 9);
  // Un solo archivo de dos ranuras (1 KB), sin temporales ni copias del formato anterior
  assert(fs.existe(EstadoPersistente::RANURAS) && fs.archivos[EstadoPersistente::RANURAS].durable.size() == 1024);
  assert(!fs.existe("/estado.abn") && !fs.existe(EstadoPersistente::ARCHIVO) && !fs.existe(EstadoPersistente::ANTERIOR) &&
         !fs.existe(EstadoPersistente::TEMPORAL));
  // Los guardados siguientes escriben en su sitio con el archivo ya abierto: ni lo vuelven a abrir ni tocan el
  // directorio (#129)
  const long aperturas = fs.aperturasEditar;
  const size_t archivos = fs.archivos.size();
  for (uint32_t i = 0; i < 10; i++) assert(e.fijarHastaAcusado(31 + i));
  assert(fs.aperturasEditar == aperturas && fs.archivos.size() == archivos);
  EstadoPersistente tras(fs);
  assert(tras.cargar() && tras.estado().hastaAcusado == 40);
}

// El formato anterior (32 B por copia, magia EST1): para probar la migración
std::vector<uint8_t> estadoViejo(uint32_t generacion, const Estado &e) {
  std::vector<uint8_t> r(32);
  const uint32_t campos[] = {generacion, e.siguienteId, e.hastaAcusado, e.versionListas, e.versionTarifas,
                             e.secuenciaPaquetes};
  memcpy(r.data(), "EST1", 4);
  for (int i = 0; i < 6; i++)
    for (int b = 0; b < 4; b++) r[4 + 4 * i + b] = campos[i] >> (8 * b);
  const uint32_t c = crc32(r.data(), 28);
  for (int b = 0; b < 4; b++) r[28 + b] = c >> (8 * b);
  return r;
}

void ponerArchivo(FsFalso &fs, const char *ruta, const std::vector<uint8_t> &d) {
  fs.archivos[ruta].durable = fs.archivos[ruta].cache = d;
}

void estadoMigraDelFormatoAnterior() {
  Estado viejo;
  viejo.siguienteId = 77;
  viejo.hastaAcusado = 70;
  viejo.versionListas = 11;
  viejo.versionTarifas = 1794792961;
  viejo.secuenciaPaquetes = 96;
  Estado anterior = viejo;
  anterior.hastaAcusado = 60;
  {
    FsFalso fs;
    ponerArchivo(fs, EstadoPersistente::ARCHIVO, estadoViejo(8, viejo));
    ponerArchivo(fs, EstadoPersistente::ANTERIOR, estadoViejo(7, anterior));
    EstadoPersistente e(fs);
    assert(e.cargar() && e.estado().hastaAcusado == 70 && e.estado().siguienteId == 77 &&
           e.estado().versionTarifas == 1794792961);
    assert(e.siguienteSecuencia() == 97);  // sigue desde lo reservado
    assert(fs.existe(EstadoPersistente::RANURAS) && !fs.existe(EstadoPersistente::ARCHIVO) &&
           !fs.existe(EstadoPersistente::ANTERIOR));
    EstadoPersistente r(fs);
    assert(r.cargar() && r.estado().hastaAcusado == 70);
  }
  // Un corte en cada operación de la migración: siempre arranca con el estado de antes, y la siguiente vez termina
  int cortes = 0;
  for (long k = 0; k < 20; k++) {
    FsFalso fs;
    ponerArchivo(fs, EstadoPersistente::ARCHIVO, estadoViejo(8, viejo));
    ponerArchivo(fs, EstadoPersistente::ANTERIOR, estadoViejo(7, anterior));
    fs.programarCorte(k);
    try {
      EstadoPersistente e(fs);
      e.cargar();
    } catch (CorteDeEnergia &) {
      cortes++;
      fs.sinCorte();
      fs.aplicarCorte();
    }
    fs.sinCorte();
    EstadoPersistente r(fs);
    assert(r.cargar() && r.estado().hastaAcusado == 70 && r.estado().secuenciaPaquetes == 96);
    assert(!fs.existe(EstadoPersistente::ARCHIVO) && !fs.existe(EstadoPersistente::ANTERIOR));
  }
  assert(cortes >= 4);
}

void estadoCortePorCadaOperacion() {
  // Se corta la luz en cada una de las operaciones de un guardado: siempre queda un estado entero,
  // el anterior o el nuevo, y nunca algo a medias
  for (long k = 0; k < 12; k++) {
    FsFalso fs;
    {
      EstadoPersistente e(fs);
      e.cargar();
      assert(e.fijarHastaAcusado(10) && e.fijarVersiones(3, 4));  // estado anterior, ya guardado
    }
    bool cortado = false;
    {
      EstadoPersistente e(fs);
      assert(e.cargar());
      fs.programarCorte(k);
      try {
        e.fijarHastaAcusado(25);
        e.fijarVersiones(5, 6);
      } catch (CorteDeEnergia &) {
        cortado = true;
      }
    }
    fs.sinCorte();
    if (cortado) fs.aplicarCorte();
    EstadoPersistente r(fs);
    assert(r.cargar());
    const Estado &s = r.estado();
    const bool anterior = s.hastaAcusado == 10 && s.versionListas == 3 && s.versionTarifas == 4;
    const bool medio = s.hastaAcusado == 25 && s.versionListas == 3 && s.versionTarifas == 4;
    const bool nuevo = s.hastaAcusado == 25 && s.versionListas == 5 && s.versionTarifas == 6;
    assert(anterior || medio || nuevo);
    assert(r.fijarVersiones(8, 8));  // y se puede seguir guardando
  }
}

void estadoCaeEnLaCopiaAnterior() {
  FsFalso fs;
  EstadoPersistente e(fs);
  e.cargar();
  e.fijarHastaAcusado(10);
  e.fijarHastaAcusado(20);  // ranura 0 = 10 (generación 1), ranura 1 = 20 (generación 2)
  auto &d = fs.archivos[EstadoPersistente::RANURAS].durable;
  d[512 + ArchivoRanuras::TAM_CABECERA + 4] ^= 0xFF;  // se corrompe hasta_acusado en la ranura vigente
  fs.archivos[EstadoPersistente::RANURAS].cache = d;
  EstadoPersistente r(fs);
  assert(r.cargar() && r.estado().hastaAcusado == 10);  // el CRC no cuadra: se usa la otra ranura
  assert(r.fijarHastaAcusado(30));
  EstadoPersistente r2(fs);
  assert(r2.cargar() && r2.estado().hastaAcusado == 30);
}

void secuenciaNuncaSeRepite50Cortes() {
  FsFalso fs;
  uint32_t mayorEntregada = 0;
  int cortes = 0;
  for (int ronda = 0; ronda < 50; ronda++) {
    EstadoPersistente e(fs);
    e.cargar();
    fs.programarCorte(1 + fs.siguienteAzar() % 7);  // cien secuencias hacen ~8 operaciones de disco (4 guardados)
    try {
      for (int i = 0; i < 100; i++) {
        const uint32_t s = e.siguienteSecuencia();
        assert(s != 0);
        assert(s > mayorEntregada);  // nunca una que ya se entregó, ni siquiera antes del corte
        mayorEntregada = s;
      }
    } catch (CorteDeEnergia &) {
      cortes++;
      fs.sinCorte();
      fs.aplicarCorte();
    }
    fs.sinCorte();
  }
  assert(cortes == 50);  // las 50 rondas terminaron en un corte de energía
  EstadoPersistente e(fs);
  e.cargar();
  assert(e.siguienteSecuencia() > mayorEntregada);
}

// --- Cola de eventos -----------------------------------------------------------------------

void colaBasica() {
  FsFalso fs;
  EstadoPersistente est(fs);
  est.cargar();
  ColaEventos cola(fs, est, alIncidencia, 1000, 50);
  assert(cola.iniciar() && cola.registros() == 0 && cola.siguienteId() == 1);

  std::vector<sp::Evento> guardados;
  for (uint32_t i = 1; i <= 100; i++) {
    sp::Evento e = evento(i);
    assert(cola.agregar(e) && e.idEvento == i);
    guardados.push_back(e);
  }
  assert(cola.registros() == 100 && cola.ultimoId() == 100 && cola.pendientes() == 100);
  assert(fs.archivos[ColaEventos::ARCHIVO].durable.size() == 100 * sp::TAM_EVENTO);  // todo quedó vaciado a disco

  sp::Evento sal[30];
  assert(cola.leerDesde(0, sal, 30) == 30 && sal[0].idEvento == 1 && sal[29].idEvento == 30);
  assert(igual(sal[7], guardados[7]));
  assert(cola.leerDesde(95, sal, 30) == 5 && sal[0].idEvento == 96 && igual(sal[4], guardados[99]));
  assert(cola.leerDesde(100, sal, 30) == 0);

  // Un acuse de menos de la mitad no reescribe; de más de la mitad sí (con 50 o más registros: límite de la prueba)
  assert(cola.acusarHasta(40) && cola.registros() == 100 && cola.compactaciones() == 0);
  assert(cola.acusarHasta(60) && cola.registros() == 40 && cola.compactaciones() == 1);
  assert(cola.pendientes() == 40 && cola.leerDesde(60, sal, 30) == 30 && sal[0].idEvento == 61 && igual(sal[0], guardados[60]));
  assert(fs.archivos[ColaEventos::ARCHIVO].durable.size() == 40 * sp::TAM_EVENTO);

  // Los ids siguen donde iban, incluso con todo confirmado y el archivo vacío, y tras reiniciar
  sp::Evento e = evento(101);
  assert(cola.agregar(e) && e.idEvento == 101);
  assert(cola.acusarHasta(101) && cola.registros() == 41 && cola.pendientes() == 0);  // 41 < límite: no se reescribe
  EstadoPersistente est2(fs);
  est2.cargar();
  ColaEventos cola2(fs, est2, alIncidencia, 1000, 50);
  assert(cola2.iniciar() && cola2.registros() == 41 && cola2.siguienteId() == 102);
  sp::Evento f = evento(102);
  assert(cola2.agregar(f) && f.idEvento == 102);
}

void compactacionPorPasos() {
  FsFalso fs;
  EstadoPersistente est(fs);
  est.cargar();
  ColaEventos cola(fs, est, alIncidencia, 1000, 50);
  cola.iniciar();
  for (uint32_t i = 1; i <= 100; i++) {
    sp::Evento e = evento(i);
    assert(cola.agregar(e));
  }
  // Solo se guarda el acuse: el archivo sigue entero y la compactación queda pendiente
  assert(cola.acusarHasta(60, false) && cola.ultimoAcusado() == 60 && cola.registros() == 100);
  assert(cola.compactacionPendiente() && cola.compactaciones() == 0);
  // quedan registros (61 a 100): un solo paso, sin escribir el estado (el último registro dice por dónde van los ids)
  const uint32_t generacion = est.generacion();
  assert(cola.compactarPaso() && cola.registros() == 40 && !cola.compactacionPendiente() && cola.compactaciones() == 1);
  assert(est.generacion() == generacion);
  sp::Evento nuevo = evento(0);
  assert(cola.agregar(nuevo) && nuevo.idEvento == 101);
  sp::Evento sal[50];
  assert(cola.leerDesde(60, sal, 50) == 41 && sal[0].idEvento == 61 && sal[40].idEvento == 101);
  assert(cola.compactarPaso());  // sin nada pendiente no hace nada
  // un acuse que no llega a la mitad no deja nada pendiente
  assert(cola.acusarHasta(70, false) && !cola.compactacionPendiente());
  // un acuse mayor que lo que hay: los ids siguen desde ahí (con el archivo vacío) y se guarda en el paso 1
  assert(cola.acusarHasta(130, false) && cola.compactacionPendiente() && cola.ultimoId() == 130);
  assert(cola.compactarPaso() && est.estado().siguienteId == 131 && cola.registros() == 41);  // se vaciará: paso 1
  assert(cola.compactarPaso() && cola.registros() == 0 && !cola.compactacionPendiente());
  sp::Evento despues = evento(0);
  assert(cola.agregar(despues) && despues.idEvento == 131);

  // Con un corte entre el acuse y la compactación, al arrancar sigue pendiente y se completa
  FsFalso fs2;
  {
    EstadoPersistente e2(fs2);
    e2.cargar();
    ColaEventos c2(fs2, e2, alIncidencia, 1000, 5);
    c2.iniciar();
    for (uint32_t i = 1; i <= 10; i++) {
      sp::Evento e = evento(i);
      assert(c2.agregar(e));
    }
    assert(c2.acusarHasta(8, false) && c2.compactacionPendiente());
  }
  EstadoPersistente e3(fs2);
  e3.cargar();
  ColaEventos c3(fs2, e3, alIncidencia, 1000, 5);
  assert(c3.iniciar() && c3.compactacionPendiente() && c3.registros() == 10);
  assert(c3.compactarPaso() && c3.registros() == 2 && !c3.compactacionPendiente() && c3.siguienteId() == 11);

  // Un corte de energía en cada operación de los dos pasos
  int cortes = 0;
  for (long k = 0;; k++) {
    FsFalso fs3;
    {
      EstadoPersistente e(fs3);
      e.cargar();
      ColaEventos c(fs3, e, alIncidencia, 1000, 50);
      c.iniciar();
      for (uint32_t i = 1; i <= 100; i++) {
        sp::Evento ev = evento(i);
        assert(c.agregar(ev));
      }
    }
    bool cortado = false;
    {
      EstadoPersistente e(fs3);
      e.cargar();
      ColaEventos c(fs3, e, alIncidencia, 1000, 50);
      c.iniciar();
      fs3.programarCorte(k);
      try {
        c.acusarHasta(60, false);
        c.compactarPaso();
        c.compactarPaso();
      } catch (CorteDeEnergia &) {
        cortado = true;
      }
    }
    fs3.sinCorte();
    if (!cortado) break;
    cortes++;
    fs3.aplicarCorte();
    EstadoPersistente e(fs3);
    e.cargar();
    ColaEventos c(fs3, e, alIncidencia, 1000, 50);
    assert(c.iniciar() && c.ultimoId() == 100 && c.siguienteId() == 101);
    const uint32_t acusado = e.estado().hastaAcusado;
    assert(acusado == 0 || acusado == 60);
    sp::Evento s[100];
    const size_t n = c.leerDesde(acusado, s, 100);
    assert(n == 100 - acusado);  // los eventos sin acuse están todos
    for (size_t i = 0; i < n; i++) assert(s[i].idEvento == acusado + 1 + i);
    // se completa lo que falte
    c.acusarHasta(60, false);
    while (c.compactacionPendiente()) assert(c.compactarPaso());
    assert(c.registros() == 40 && c.leerDesde(60, s, 100) == 40);
  }
  assert(cortes >= 8);
}

void servidorConfirmaMasDeLoQueHay() {
  // Se perdió la tarjeta y el validador empieza de cero, pero el servidor ya tiene hasta el evento 130
  FsFalso fs;
  EstadoPersistente est(fs);
  est.cargar();
  ColaEventos cola(fs, est, alIncidencia);
  cola.iniciar();
  for (uint32_t i = 1; i <= 3; i++) {
    sp::Evento e = evento(i);
    cola.agregar(e);
  }
  assert(cola.acusarHasta(130));
  assert(cola.ultimoId() == 130 && cola.pendientes() == 0 && cola.registros() == 0);
  sp::Evento e = evento(4);
  assert(cola.agregar(e) && e.idEvento == 131 && cola.pendientes() == 1);  // el siguiente es el 131, no el 4

  // y se mantiene tras reiniciar
  EstadoPersistente est2(fs);
  est2.cargar();
  ColaEventos cola2(fs, est2, alIncidencia);
  assert(cola2.iniciar() && cola2.ultimoId() == 131 && cola2.pendientes() == 1);
  sp::Evento f = evento(5);
  assert(cola2.agregar(f) && f.idEvento == 132);
}

void registroIncompletoSeDescarta() {
  FsFalso fs;
  EstadoPersistente est(fs);
  est.cargar();
  ColaEventos cola(fs, est, alIncidencia);
  cola.iniciar();
  for (uint32_t i = 1; i <= 5; i++) {
    sp::Evento e = evento(i);
    cola.agregar(e);
  }
  // Un corte dejó medio registro al final
  auto &a = fs.archivos[ColaEventos::ARCHIVO];
  a.durable.insert(a.durable.end(), 30, 0xAB);
  a.cache = a.durable;

  incidencias = 0;
  EstadoPersistente est2(fs);
  est2.cargar();
  ColaEventos c2(fs, est2, alIncidencia);
  assert(c2.iniciar());
  assert(incidencias == 1);  // se avisó de la incidencia
  assert(c2.registros() == 5 && c2.ultimoId() == 5);
  assert(fs.archivos[ColaEventos::ARCHIVO].durable.size() == 5 * sp::TAM_EVENTO);
  sp::Evento e = evento(6);
  assert(c2.agregar(e) && e.idEvento == 6);
}

void escrituraFallidaNoDesalinea() {
  FsFalso fs;
  EstadoPersistente est(fs);
  est.cargar();
  ColaEventos cola(fs, est, alIncidencia);
  cola.iniciar();
  sp::Evento e1 = evento(1);
  assert(cola.agregar(e1));

  fs.agregarFalla = true;  // la tarjeta escribe la mitad y falla
  sp::Evento e2 = evento(2);
  assert(!cola.agregar(e2));  // no se da el cobro por guardado
  assert(cola.registros() == 1 && cola.ultimoId() == 1);
  fs.agregarFalla = false;
  sp::Evento e3 = evento(3);
  assert(cola.agregar(e3) && e3.idEvento == 2);  // reutiliza el id: el 2 nunca se guardó
  sp::Evento sal[4];
  assert(cola.leerDesde(0, sal, 4) == 2 && igual(sal[0], e1) && igual(sal[1], e3));  // sin restos de la escritura rota
}

void compactacionCorteEnCadaOperacion() {
  // Se corta la luz en cada operación de la compactación. Los eventos sin acuse (61 a 100)
  // tienen que estar todos, una sola vez y enteros, y el siguiente id tiene que ser el 101
  for (long k = 0; k < 40; k++) {
    FsFalso fs;
    std::vector<sp::Evento> originales;
    {
      EstadoPersistente est(fs);
      est.cargar();
      ColaEventos cola(fs, est, alIncidencia, 1000, 50);
      cola.iniciar();
      for (uint32_t i = 1; i <= 100; i++) {
        sp::Evento e = evento(i);
        assert(cola.agregar(e));
        originales.push_back(e);
      }
      assert(cola.acusarHasta(40));  // todavía sin compactar
    }
    bool cortado = false;
    {
      EstadoPersistente est(fs);
      est.cargar();
      ColaEventos cola(fs, est, alIncidencia, 1000, 50);
      cola.iniciar();
      fs.programarCorte(k);
      try {
        cola.acusarHasta(60);
      } catch (CorteDeEnergia &) {
        cortado = true;
      }
    }
    fs.sinCorte();
    if (cortado) fs.aplicarCorte();

    EstadoPersistente est(fs);
    est.cargar();
    ColaEventos cola(fs, est, alIncidencia, 1000, 50);
    assert(cola.iniciar());
    assert(cola.siguienteId() == 101 && cola.ultimoId() == 100);
    const uint32_t acusado = est.estado().hastaAcusado;
    assert(acusado == 40 || acusado == 60);
    sp::Evento sal[100];
    const size_t n = cola.leerDesde(acusado, sal, 100);
    assert(n == 100 - acusado);
    for (size_t i = 0; i < n; i++) {
      assert(sal[i].idEvento == acusado + 1 + i);
      assert(igual(sal[i], originales[acusado + i]));
    }
    // Y se puede seguir trabajando
    sp::Evento e = evento(101);
    assert(cola.agregar(e) && e.idEvento == 101);
  }
}

void veinteCortesEnCobrosConsecutivos() {
  FsFalso fs;
  std::vector<sp::Evento> confirmados;  // los cobros que se mostraron como hechos en pantalla
  uint32_t semilla = 1;
  int cortes = 0;
  for (int ronda = 0; ronda < 20; ronda++) {
    {
      EstadoPersistente est(fs);
      est.cargar();
      ColaEventos cola(fs, est, alIncidencia, 8, 20);
      assert(cola.iniciar());

      // Todo cobro confirmado antes sigue ahí (los que el servidor ya confirmó pueden estar compactados)
      const uint32_t acusado = est.estado().hastaAcusado;
      std::vector<sp::Evento> en_disco(cola.registros() + 1);
      const size_t n = cola.leerDesde(0, en_disco.data(), en_disco.size());
      for (const sp::Evento &c : confirmados) {
        if (c.idEvento <= acusado) continue;
        bool esta = false;
        for (size_t i = 0; i < n && !esta; i++) esta = en_disco[i].idEvento == c.idEvento && igual(en_disco[i], c);
        assert(esta);  // un cobro confirmado en pantalla no se perdió
      }
      for (size_t i = 1; i < n; i++) assert(en_disco[i].idEvento == en_disco[i - 1].idEvento + 1);  // ids sin huecos ni repetidos

      fs.programarCorte(2 + fs.siguienteAzar() % 45);
      try {
        for (int cobro = 0; cobro < 40; cobro++) {
          sp::Evento e = evento(semilla++);
          if (cola.agregar(e)) confirmados.push_back(e);  // solo aquí se muestra el resultado en pantalla
          if (cobro % 9 == 8) cola.acusarHasta(cola.ultimoId() - 3);
        }
      } catch (CorteDeEnergia &) {
        cortes++;
      }
    }
    fs.sinCorte();
    fs.aplicarCorte();
  }
  assert(cortes >= 15);
  // Tras el último corte, también
  EstadoPersistente est(fs);
  est.cargar();
  ColaEventos cola(fs, est, alIncidencia, 8, 20);
  assert(cola.iniciar());
  assert(!confirmados.empty() && cola.ultimoId() >= confirmados.back().idEvento);
}

// #129: con los valores por defecto un acuse tras cada viaje no compacta, y el archivo se abre una sola vez
void sinCompactarTrasCadaAcuse() {
  FsFalso fs;
  EstadoPersistente est(fs);
  est.cargar();
  ColaEventos cola(fs, est, alIncidencia);  // umbral 256 y límite 2048
  assert(cola.iniciar());
  long editar = 0, lecturas = 0;  // el estado también abre en EDITAR: se cuenta desde el segundo viaje
  for (uint32_t i = 1; i <= 200; i++) {
    if (i == 2) {
      editar = fs.aperturasEditar;
      lecturas = fs.lecturas;
    }
    sp::Evento e = evento(i);
    assert(cola.agregar(e) && e.idEvento == i);
    sp::Evento sal[1];
    assert(cola.leerDesde(i - 1, sal, 1) == 1 && igual(sal[0], e));
    assert(cola.acusarHasta(i) && !cola.compactacionPendiente());  // todo confirmado tras cada viaje
    assert(cola.compactaciones() == 0 && cola.registros() == i);
  }
  assert(fs.aperturasEditar == editar && fs.lecturas == lecturas);  // ni agregar ni leerDesde abrieron el archivo
  assert(fs.archivos[ColaEventos::ARCHIVO].durable.size() == 200 * sp::TAM_EVENTO);
}

// Al llegar al umbral con todo confirmado se vacía en dos pasos y los ids siguen
void vaciarAlLlegarAlUmbral() {
  FsFalso fs;
  EstadoPersistente est(fs);
  est.cargar();
  ColaEventos cola(fs, est, alIncidencia, 20, 1000);
  cola.iniciar();
  for (uint32_t i = 1; i <= 19; i++) {
    sp::Evento e = evento(i);
    assert(cola.agregar(e));
    assert(cola.acusarHasta(i, false) && !cola.compactacionPendiente());
  }
  sp::Evento e20 = evento(20);
  assert(cola.agregar(e20));
  assert(cola.acusarHasta(20, false) && cola.compactacionPendiente() && cola.registros() == 20);
  assert(cola.compactarPaso() && est.estado().siguienteId == 21 && cola.registros() == 20);  // paso 1: siguiente_id
  assert(cola.compactarPaso() && cola.registros() == 0 && !cola.compactacionPendiente() && cola.compactaciones() == 1);
  assert(fs.archivos[ColaEventos::ARCHIVO].durable.empty());
  assert(!fs.existe(ColaEventos::TEMPORAL));
  sp::Evento e21 = evento(21);
  assert(cola.agregar(e21) && e21.idEvento == 21 && cola.registros() == 1);
  sp::Evento sal[2];
  assert(cola.leerDesde(0, sal, 2) == 1 && igual(sal[0], e21));
  // tras reiniciar, igual
  EstadoPersistente est2(fs);
  est2.cargar();
  ColaEventos c2(fs, est2, alIncidencia, 20, 1000);
  assert(c2.iniciar() && c2.registros() == 1 && c2.siguienteId() == 22 && !c2.compactacionPendiente());
}

// Un corte de energía en cada operación del vaciado: ni ids repetidos ni registros sin confirmar perdidos
void vaciadoCorteEnCadaOperacion() {
  int cortes = 0;
  for (long k = 0;; k++) {
    FsFalso fs;
    {
      EstadoPersistente est(fs);
      est.cargar();
      ColaEventos cola(fs, est, alIncidencia, 20, 1000);
      cola.iniciar();
      for (uint32_t i = 1; i <= 20; i++) {
        sp::Evento e = evento(i);
        assert(cola.agregar(e));
      }
    }
    bool cortado = false;
    {
      EstadoPersistente est(fs);
      est.cargar();
      ColaEventos cola(fs, est, alIncidencia, 20, 1000);
      cola.iniciar();
      fs.programarCorte(k);
      try {
        cola.acusarHasta(20, false);
        cola.compactarPaso();
        cola.compactarPaso();
      } catch (CorteDeEnergia &) {
        cortado = true;
      }
    }
    fs.sinCorte();
    if (!cortado) break;
    cortes++;
    fs.aplicarCorte();
    EstadoPersistente est(fs);
    est.cargar();
    ColaEventos cola(fs, est, alIncidencia, 20, 1000);
    assert(cola.iniciar() && cola.ultimoId() == 20 && cola.siguienteId() == 21);
    const uint32_t acusado = est.estado().hastaAcusado;
    assert(acusado == 0 || acusado == 20);
    sp::Evento s[20];
    const size_t n = cola.leerDesde(acusado, s, 20);
    assert(n == 20 - acusado);  // los eventos sin confirmar están todos
    for (size_t i = 0; i < n; i++) assert(s[i].idEvento == acusado + 1 + i);
    // si quedaron los 20 registros confirmados, al arrancar el vaciado sigue pendiente y se completa
    if (acusado == 20 && cola.registros() == 20) assert(cola.compactacionPendiente());
    while (cola.compactacionPendiente()) assert(cola.compactarPaso());
    sp::Evento e = evento(21);
    assert(cola.agregar(e) && e.idEvento == 21);  // el id no se repite
  }
  assert(cortes >= 4);
}

// Atasco sin conexión: pasado el límite y con la mitad confirmada se reescribe (por el temporal)
void atascoReescribe() {
  FsFalso fs;
  EstadoPersistente est(fs);
  est.cargar();
  ColaEventos cola(fs, est, alIncidencia, 1000, 30);
  cola.iniciar();
  for (uint32_t i = 1; i <= 40; i++) {
    sp::Evento e = evento(i);
    assert(cola.agregar(e));
  }
  assert(cola.acusarHasta(10) && cola.registros() == 40);  // menos de la mitad
  assert(cola.acusarHasta(25) && cola.registros() == 15 && cola.compactaciones() == 1);
  assert(cola.pendientes() == 15 && !fs.existe(ColaEventos::TEMPORAL));
  sp::Evento s[20];
  assert(cola.leerDesde(25, s, 20) == 15 && s[0].idEvento == 26 && s[14].idEvento == 40);
  sp::Evento e = evento(41);
  assert(cola.agregar(e) && e.idEvento == 41);

  // por debajo del límite no se reescribe aunque haya más de la mitad confirmada
  FsFalso fs2;
  EstadoPersistente est2(fs2);
  est2.cargar();
  ColaEventos c2(fs2, est2, alIncidencia, 1000, 50);
  c2.iniciar();
  for (uint32_t i = 1; i <= 40; i++) {
    sp::Evento ev = evento(i);
    assert(c2.agregar(ev));
  }
  assert(c2.acusarHasta(25) && c2.registros() == 40 && !c2.compactacionPendiente());
}

// El servidor confirma de más y entra un cobro antes de compactarPaso(): se vacía primero, sin ids salteados
void agregarConVaciadoPendiente() {
  FsFalso fs;
  EstadoPersistente est(fs);
  est.cargar();
  ColaEventos cola(fs, est, alIncidencia);
  cola.iniciar();
  for (uint32_t i = 1; i <= 3; i++) {
    sp::Evento e = evento(i);
    assert(cola.agregar(e));
  }
  assert(cola.acusarHasta(8, false) && cola.compactacionPendiente() && cola.ultimoId() == 8);
  sp::Evento n = evento(9);
  assert(cola.agregar(n) && n.idEvento == 9 && cola.registros() == 1 && cola.pendientes() == 1);
  sp::Evento sal[2];
  assert(cola.leerDesde(cola.ultimoAcusado(), sal, 2) == 1 && igual(sal[0], n));
  assert(!cola.compactacionPendiente());
  assert(cola.acusarHasta(9) && cola.pendientes() == 0);
  sp::Evento m = evento(10);
  assert(cola.agregar(m) && m.idEvento == 10 && cola.leerDesde(9, sal, 2) == 1 && igual(sal[0], m));

  // con un corte de energía en cada operación de ese agregar
  int cortes = 0;
  for (long k = 0;; k++) {
    FsFalso f;
    {
      EstadoPersistente e(f);
      e.cargar();
      ColaEventos c(f, e, alIncidencia);
      c.iniciar();
      for (uint32_t i = 1; i <= 3; i++) {
        sp::Evento ev = evento(i);
        assert(c.agregar(ev));
      }
      assert(c.acusarHasta(8, false));
    }
    bool cortado = false, devuelto = false;
    sp::Evento nuevo = evento(9);
    {
      EstadoPersistente e(f);
      e.cargar();
      ColaEventos c(f, e, alIncidencia);
      c.iniciar();
      f.programarCorte(k);
      try {
        devuelto = c.agregar(nuevo);
      } catch (CorteDeEnergia &) {
        cortado = true;
      }
    }
    f.sinCorte();
    if (!cortado) break;
    cortes++;
    f.aplicarCorte();
    EstadoPersistente e(f);
    e.cargar();
    ColaEventos c(f, e, alIncidencia);
    assert(c.iniciar() && !devuelto && c.ultimoId() >= 8 && c.siguienteId() >= 9);
    sp::Evento otro = evento(10);
    assert(c.agregar(otro) && otro.idEvento >= 9);  // nunca se repite ni se baja de 9
    sp::Evento s[4];
    const size_t cuantos = c.leerDesde(8, s, 4);
    assert(cuantos >= 1 && s[cuantos - 1].idEvento == otro.idEvento);
    for (size_t i = 1; i < cuantos; i++) assert(s[i].idEvento == s[i - 1].idEvento + 1);
  }
  assert(cortes >= 2);

  // ids no consecutivos por otra causa y registros sin confirmar: agregar() no trunca ni pierde nada
  FsFalso g;
  {
    auto &arch = g.archivos[ColaEventos::ARCHIVO];
    for (uint32_t id : {1, 2, 5, 6}) {
      sp::Evento ev = evento(id);
      ev.idEvento = id;
      uint8_t r[sp::TAM_EVENTO];
      assert(sp::eventoABytes(ev, r) != 0);
      arch.durable.insert(arch.durable.end(), r, r + sizeof(r));
    }
    arch.cache = arch.durable;
  }
  EstadoPersistente eg(g);
  eg.cargar();
  ColaEventos cg(g, eg, alIncidencia);
  assert(cg.iniciar() && cg.registros() == 4 && cg.ultimoId() == 6);
  sp::Evento nuevoG = evento(7);
  assert(cg.agregar(nuevoG) && nuevoG.idEvento == 7 && cg.registros() == 5);
  assert(g.archivos[ColaEventos::ARCHIVO].durable.size() == 5 * sp::TAM_EVENTO);
  assert(cg.compactaciones() == 0 && eg.estado().siguienteId != 8);  // no se vació ni se guardó siguiente_id
}

// Si una operación sobre el handle falla se suelta y se reabre en la siguiente llamada
void reabrirTrasFalloDelHandle() {
  FsFalso fs;
  EstadoPersistente est(fs);
  est.cargar();
  ColaEventos cola(fs, est, alIncidencia);
  cola.iniciar();
  sp::Evento e1 = evento(1);
  const long base = fs.aperturasEditar;
  assert(cola.agregar(e1) && fs.aperturasEditar == base);
  fs.agregarFalla = true;
  sp::Evento e2 = evento(2);
  assert(!cola.agregar(e2) && cola.registros() == 1);
  fs.agregarFalla = false;
  sp::Evento e3 = evento(3);
  assert(cola.agregar(e3) && e3.idEvento == 2 && fs.aperturasEditar == base + 1);  // una sola reapertura
  sp::Evento sal[3];
  assert(cola.leerDesde(0, sal, 3) == 2 && igual(sal[0], e1) && igual(sal[1], e3));
  sp::Evento e4 = evento(4);
  assert(cola.agregar(e4) && fs.aperturasEditar == base + 1);  // y vuelve a ir con el handle abierto

  // un resto de más de un registro tras el último (escritura rota de una versión anterior) se quita al reabrir
  FsFalso fs2;
  EstadoPersistente est2(fs2);
  est2.cargar();
  ColaEventos c2(fs2, est2, alIncidencia);
  c2.iniciar();
  sp::Evento a = evento(1);
  assert(c2.agregar(a));
  fs2.agregarFalla = true;
  sp::Evento b = evento(2);
  assert(!c2.agregar(b));
  fs2.agregarFalla = false;
  auto &arch = fs2.archivos[ColaEventos::ARCHIVO];
  arch.cache.insert(arch.cache.end(), 100, 0xCD);  // sobra más de un registro
  arch.durable = arch.cache;
  sp::Evento c = evento(3);
  assert(c2.agregar(c) && c.idEvento == 2);
  assert(fs2.archivos[ColaEventos::ARCHIVO].durable.size() == 2 * sp::TAM_EVENTO);

  // soltar() (antes de re-montar la microSD): la siguiente operación reabre sola
  const long antes = fs2.aperturasEditar;
  c2.soltar();
  sp::Evento sal2[3];
  assert(c2.leerDesde(0, sal2, 3) == 2 && fs2.aperturasEditar == antes + 1);
  c2.soltar();
  sp::Evento d = evento(4);
  assert(c2.agregar(d) && d.idEvento == 3 && c2.registros() == 3 && fs2.aperturasEditar == antes + 2);
}

}  // namespace

int main() {
  crc();
  estadoBasico();
  estadoCortePorCadaOperacion();
  estadoCaeEnLaCopiaAnterior();
  estadoMigraDelFormatoAnterior();
  printf("  estado en dos ranuras: guardados sin abrir ni tocar el directorio, y migración desde .bin/.bak con cortes OK\n");
  secuenciaNuncaSeRepite50Cortes();
  colaBasica();
  compactacionPorPasos();
  printf("  compactación por pasos: acuse aparte, siguiente_id y reescritura en dos pasos, pendiente tras reiniciar y cortes de energía OK\n");
  servidorConfirmaMasDeLoQueHay();
  registroIncompletoSeDescarta();
  escrituraFallidaNoDesalinea();
  compactacionCorteEnCadaOperacion();
  veinteCortesEnCobrosConsecutivos();
  sinCompactarTrasCadaAcuse();
  vaciarAlLlegarAlUmbral();
  vaciadoCorteEnCadaOperacion();
  atascoReescribe();
  reabrirTrasFalloDelHandle();
  agregarConVaciadoPendiente();
  printf("  #129: eventos.bin abierto una vez, sin compactar tras cada acuse, vaciado al umbral con cortes, reescritura en atascos y reapertura OK\n");
  puts("M3-01/02 almacenamiento: estado atómico (50 cortes), cola binaria, compactación y 20 cortes en cobros OK");
}
