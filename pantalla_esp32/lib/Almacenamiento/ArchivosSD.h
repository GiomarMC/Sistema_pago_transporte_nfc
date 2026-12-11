// Archivos en la microSD de la ESP32 (M3), para el almacenamiento del validador.
//
// Todos los nombres van dentro de una carpeta (p. ej. "/" para la raíz o "/m3prueba" para
// no mezclarse con otros datos). Solo existe en la placa: usa la biblioteca SD de Arduino.
#pragma once

#ifdef ARDUINO

#include <Arduino.h>

#include "Archivos.h"

class ArchivosSD : public SistemaArchivos {
 public:
  // carpeta: "" o "/" para la raíz; si no, p. ej. "/m3prueba" (se crea en iniciar())
  // directo: abre con descriptores POSIX, sin búfer (en vez del File de Arduino, que reserva un búfer de 512 B por archivo): lo usa
  // la capa cifrada, que ya guarda su propio bloque de 512 B por archivo abierto. `montaje` es el punto de montaje
  // del VFS con que se montó la microSD (SD.begin(..., "/sd")).
  explicit ArchivosSD(const char *carpeta = "", bool directo = false, const char *montaje = "/sd")
      : carpeta_(carpeta), directo_(directo), montaje_(montaje) {}

  // La microSD ya debe estar montada (SD.begin). Crea la carpeta si hace falta.
  bool iniciar();

  std::unique_ptr<Archivo> abrir(const char *ruta, Modo modo) override;
  bool existe(const char *ruta) override;
  bool borrar(const char *ruta) override;
  bool renombrar(const char *de, const char *a) override;
  bool crearCarpeta(const char *carpeta) override;
  bool listar(const char *carpeta, std::vector<std::string> &nombres) override;

 private:
  bool completa(const char *ruta, char *salida, size_t n) const;
  String carpeta_;
  bool directo_;
  String montaje_;
};

#endif  // ARDUINO
