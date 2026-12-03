from html.parser import HTMLParser

from django.test import SimpleTestCase, override_settings
from django.contrib.staticfiles import finders


class Identificadores(HTMLParser):
    def __init__(self):
        super().__init__()
        self.identificadores = []

    def handle_starttag(self, etiqueta, atributos):
        identificador = dict(atributos).get("id")
        if identificador:
            self.identificadores.append(identificador)


@override_settings(PORTAL_EN_RUTA_MI=True)
class PaginasPortalTests(SimpleTestCase):
    rutas = (
        "", "ingresar/", "activar/", "recuperar/", "restablecer/",
        "movimientos/", "recargar/", "recargar/resultado/", "tarjeta/",
        "seguridad/", "perfil/",
    )

    def test_rutas_y_estructura(self):
        for ruta in self.rutas:
            with self.subTest(ruta=ruta):
                respuesta = self.client.get(f"/mi/{ruta}?simulado=1")
                self.assertEqual(respuesta.status_code, 200)
                self.assertContains(respuesta, 'id="contenido"')
                self.assertContains(respuesta, "portal/js/paginas.js")
                self.assertIn("csrftoken", respuesta.cookies)

    def test_verificacion_sun_sigue_disponible(self):
        # Sin p ni m el enlace no es válido; los demás casos están en tests_sun.py
        self.assertEqual(self.client.get("/mi/t").status_code, 400)

    def test_identificadores_unicos_en_cada_pagina(self):
        for ruta in self.rutas:
            with self.subTest(ruta=ruta):
                pagina = Identificadores()
                pagina.feed(self.client.get(f"/mi/{ruta}?simulado=1").content.decode())
                self.assertEqual(len(pagina.identificadores), len(set(pagina.identificadores)))

    def test_archivos_estaticos_del_portal(self):
        for nombre in ("css/portal.css", "js/api-simulada.js", "js/api.js", "js/cliente.js",
                       "js/app.js", "js/paginas.js", "js/intentos.js", "js/reposicion.js"):
            with self.subTest(nombre=nombre):
                self.assertIsNotNone(finders.find(f"portal/{nombre}"))


class AtributosEnLinea(HTMLParser):
    """Detecta lo que la CSP `default-src 'self'` bloquearía en el HTML."""

    def __init__(self):
        super().__init__()
        self.problemas = []
        self.iconos = []

    def handle_starttag(self, etiqueta, atributos):
        for nombre, valor in atributos:
            if nombre == "style" or nombre.startswith("on"):
                self.problemas.append(f"<{etiqueta} {nombre}=...>")
        datos = dict(atributos)
        if etiqueta == "script" and not datos.get("src"):
            self.problemas.append("<script> sin src")
        if etiqueta == "link" and "icon" in (datos.get("rel") or ""):
            self.iconos.append(datos.get("href"))


@override_settings(PORTAL_EN_RUTA_MI=True)
class CspPortalTests(SimpleTestCase):
    def test_sin_estilos_ni_scripts_en_linea_y_con_favicon(self):
        for ruta in PaginasPortalTests.rutas:
            with self.subTest(ruta=ruta):
                pagina = AtributosEnLinea()
                pagina.feed(self.client.get(f"/mi/{ruta}?simulado=1").content.decode())
                self.assertEqual(pagina.problemas, [])
                self.assertEqual(len(pagina.iconos), 1)
                self.assertTrue(pagina.iconos[0].endswith("portal/favicon.svg"))
        self.assertIsNotNone(finders.find("portal/favicon.svg"))
