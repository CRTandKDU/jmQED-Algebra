/*
 ____________________________________________________________ 
/ joy_repl.c -- A simple REPL for Joy (joy_repl [file.joy]*) \
|                                                            |
\ Written on 2026-12-27.                                     /
 ------------------------------------------------------------ 
        \   ^__^
         \  (oo)\_______
            (__)\       )\/\
                ||----w |
                ||     ||
*/


#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "joy_callback.h"
#include "joy.h"

#ifdef JOY_REPL_STATS
/* Callback Statistics */
static int64_t S_pop = 0, S_push = 0, S_def = 0;

void print_stats( const joy_vm_t *vm ) {
  printf( "\rPUSH (%8I64d) - POP (%8I64d) - LEN (%8I64d) - DEF (%8I64d)",
          S_push, S_pop, joy_stack_depth(vm), S_def );
  // Force the output buffer to print immediately without waiting for \n
  fflush(stdout);  
}
#endif

static void print_value(const joy_vm_t *vm, joy_value_t v) {
  switch (v.type) {
  case JOY_INT:
    printf("%" PRId64, v.data.i);
    break;
  case JOY_CHAR:
    if (v.data.c == '\n')      printf("'\\n'");
    else if (v.data.c == '\t') printf("'\\t'");
    else if (v.data.c == '\\') printf("'\\\\'");
    else if (v.data.c == '\'') printf("'\\''");
    else                       printf("'%c'", v.data.c);
    break;
  case JOY_STRING:
    printf("\"%s\"", v.data.s ? v.data.s : "");
    break;
  case JOY_SYMBOL:
    printf("%s", joy_symbol_name(vm, v.data.sym));
    break;
  case JOY_BOOLEAN:
    printf("%s", v.data.b ? "true" : "false");
    break;
  case JOY_LIST:
    printf("[");
    for (joy_list_t *p = v.data.list; p; p = p->tail) {
      if (p != v.data.list) printf(" ");
      print_value(vm, p->head);
    }
    printf("]");
    break;
  case JOY_PRIMITIVE:
    printf("<primitive>");
    break;
  }
}

static void print_stack(const joy_vm_t *vm) {
  size_t depth = joy_stack_depth(vm);
#ifdef JOY_REPL_STATS
  print_stats(vm );
#endif  
  if (depth == 0) {
    printf("\nStack: (empty)\n");
    return;
  }
  printf("\nStack: ");
  /* for (size_t i = 0; i < depth; i++) { */
  /*     joy_value_t v; */
  /*     if (joy_stack_peek(vm, i, &v) == JOY_OK) { */
  /*         print_value(vm, v); */
  /*         if (i < depth - 1) printf(" "); */
  /*     } */
  /* } */
  for (size_t i = depth; i > 0; i--) {
    joy_value_t v;
    if (joy_stack_peek(vm, i - 1, &v) == JOY_OK) {
      print_value(vm, v);
      if (i > 1) printf(" ");
    }
  }

  printf("\n");
}

#ifdef JOY_REPL_STATS
/* Stats */

/* Callbacks */
static void repl_cb_pop( void *vvm ){
  joy_vm_t *vm = (joy_vm_t *) vvm;
  S_pop++;
  print_stats(vm );
}
static void repl_cb_push( void *vvm, void *val){
  joy_vm_t *vm = (joy_vm_t *) vvm;
  S_push++;
  print_stats(vm );
}
static void repl_cb_define( void *vvm, void* val ){
  joy_vm_t *vm = (joy_vm_t *) vvm;
  S_def++;
  print_stats(vm );
}

/* Getters */
static void prim_pops(joy_vm_t *vm) {
  joy_stack_push_int(vm, S_pop);
}
static void prim_pushes(joy_vm_t *vm) {
  joy_stack_push_int(vm, S_push);
}
static void prim_defs(joy_vm_t *vm) {
  joy_stack_push_int(vm, S_def);
}

/* Setters */
static void prim_pops_set(joy_vm_t *vm) {
  int64_t val;
  joy_status_t ret = joy_stack_pop_int(vm, &val);
  if( JOY_OK == ret ) S_pop = val;
}
static void prim_pushes_set(joy_vm_t *vm) {
  int64_t val;
  joy_status_t ret = joy_stack_pop_int(vm, &val);
  if( JOY_OK == ret ) S_push = val;
}
#endif


int main(int argc, char **argv) {

  jipc_mm_t *mm = jipc_mm_create_default();
  if (!mm) {
    fprintf(stderr, "Failed to create memory manager\n");
    return 1;
  }
#ifdef JOY_REPL_STATS
  joy_cbapi_ptr cbapi;
  cbapi = (joy_cbapi_ptr) malloc( sizeof(joy_cbapi_rec) );
  cbapi->cb_pop    = repl_cb_pop;
  cbapi->cb_push   = repl_cb_push;
  cbapi->cb_define = repl_cb_define;

  joy_vm_t *vm = joy_create_cb( mm, cbapi );
#else
  joy_vm_t *vm = joy_create(mm);
#endif
  if (!vm) {
    fprintf(stderr, "Failed to create Joy VM\n");
    jipc_mm_destroy(mm);
    return 1;
  }

#ifdef JOY_REPL_STATS
  joy_register_primitive(vm, "stat_pop", prim_pops);
  joy_register_primitive(vm, "stat_push", prim_pushes);
  joy_register_primitive(vm, "stat_def", prim_defs);
  joy_register_primitive(vm, "stat_pop_set", prim_pops_set);
  joy_register_primitive(vm, "stat_push_set", prim_pushes_set);
#endif
  
  /* Load file from command line if provided */
  if (argc > 1) {
    short i;
    for( i=1; i<argc; i++ ){
      joy_status_t st = joy_load_file(vm, argv[i]);
      if (st != JOY_OK) {
        fprintf(stderr, "Error loading %s: %s\n", argv[i], joy_error_string(vm));
        joy_destroy(vm);
        jipc_mm_destroy(mm);
        return 1;
      }
      print_stack(vm);
    }
  }
  printf( "\n" );
  printf("Joy REPL - Type 'quit' to exit\n");
  printf("Enter Joy expressions to evaluate\n\n");

  char line[4096];
  while (1) {
    printf("joy> ");
    fflush(stdout);

    if (!fgets(line, sizeof(line), stdin)) {
      printf("\n");
      break;
    }

    size_t len = strlen(line);
    if (len > 0 && line[len - 1] == '\n') {
      line[--len] = '\0';
    }
    if (len > 0 && line[len - 1] == '\r') {
      line[--len] = '\0';
    }
    if (len == 0) continue;

    if (strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0) {
      break;
    }

    joy_status_t status = joy_execute_string(vm, line);
    if (status != JOY_OK) {
      printf("Error: %s\n", joy_error_string(vm));
      print_stack(vm);
    } else {
      print_stack(vm);
    }
  }

  joy_destroy(vm);
  jipc_mm_destroy(mm);

  printf("Goodbye!\n");
  return 0;
}
