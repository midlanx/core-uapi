# Las pruebas del extractor.
#
# extractor-unit: cada unidad pura aislada, con la entrada armada en la prueba y el valor esperado escrito en la
# prueba (sale del estándar de C, LP64 de x86_64). Sin archivos, red, procesos ni libclang: no enlazan libclang.
# Corren con ASan y UBSan (las opciones del proyecto). Salida TAP.
foreach t : ['analysis', 'cexpr', 'defs', 'json', 'manifest', 'syscall', 'tdesc']
  test('unit ' + t,
    executable('unit_' + t, 'unit_' + t + '.c', dependencies: puro_dep, build_by_default: true),
    protocol: 'tap', suite: 'extractor-unit')
endforeach

# extractor-integracion: pocas y chicas, sólo lo que la unit no puede cubrir. libclang parsea C escrito en la
# prueba, en memoria (unsaved files), para los adaptadores: CXType → descriptor, __do_sys_* y sus parámetros,
# los tokens de las macros, el resolvedor de tipos y la clase de los retornos. Y un smoke del binario.
test('integracion libclang',
  executable('integ_libclang', 'integ_libclang.c', dependencies: adaptador_dep, build_by_default: true),
  protocol: 'tap', suite: 'extractor-integracion')
test('integracion binario sin argumentos',
  executable('integ_smoke', 'integ_smoke.c', build_by_default: true),
  args: [extractor], protocol: 'tap', suite: 'extractor-integracion')
