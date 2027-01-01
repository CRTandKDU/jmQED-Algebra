#ifndef JOY_CALLBACK_H
#define JOY_CALLBACK_H

typedef void (*joy_cb_pop)     ( void* );
typedef void (*joy_cb_push)    ( void*, void* );
typedef void (*joy_cb_define)  ( void*, void* );

typedef struct joy_cbapi_rec {
  joy_cb_pop     cb_pop;
  joy_cb_push    cb_push;
  joy_cb_define  cb_define;
} joy_cbapi_rec, *joy_cbapi_ptr;

#endif

