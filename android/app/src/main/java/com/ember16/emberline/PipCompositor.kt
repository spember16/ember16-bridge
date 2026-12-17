// EMBERLINE on a phone: DUAL picture-in-picture. Both cameras draw into textures; on each back-camera frame the GPU
// draws the back picture full frame and the front picture in a corner (white edge), into the video encoder's input,
// stamped with the back frame's time. The cameras' texture transforms already turn each picture upright for the
// phone held upright (measured on a Galaxy S25), so the frame is composed upright (portrait, `out` = e.g. 1080x1920)
// and the file's rotation is how the phone was held; the corner is picked so it lands bottom-right after that.
// Licence: AGPL-3.0, as EMBER16.
package com.ember16.emberline

import android.graphics.SurfaceTexture
import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.EGLContext
import android.opengl.EGLDisplay
import android.opengl.EGLExt
import android.opengl.EGLSurface
import android.opengl.GLES11Ext
import android.opengl.GLES20
import android.os.Handler
import android.os.HandlerThread
import android.util.Size
import android.view.Surface
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.FloatBuffer
import java.util.concurrent.CountDownLatch

class PipCompositor(private val encoderInput: Surface, private val out: Size, frontSize: Size, private val rotation: Int) {
    private val thread = HandlerThread("emberline pip").apply { start() }
    private val handler = Handler(thread.looper)
    private var dpy: EGLDisplay = EGL14.EGL_NO_DISPLAY
    private var ctx: EGLContext = EGL14.EGL_NO_CONTEXT
    private var surf: EGLSurface = EGL14.EGL_NO_SURFACE
    private var prog = 0
    private var texBack = 0
    private var texFront = 0
    lateinit var stBack: SurfaceTexture; private set
    lateinit var stFront: SurfaceTexture; private set
    lateinit var backSurface: Surface; private set
    lateinit var frontSurface: Surface; private set
    @Volatile private var frontNew = false
    @Volatile private var released = false
    private val m = FloatArray(16)

    private val quad: FloatBuffer = floatBuf(floatArrayOf(-1f, -1f, 1f, -1f, -1f, 1f, 1f, 1f))
    private val tex: FloatBuffer = floatBuf(floatArrayOf(0f, 0f, 1f, 0f, 0f, 1f, 1f, 1f))

    init {
        val done = CountDownLatch(1)
        handler.post { setup(frontSize); done.countDown() }
        done.await()
    }

    private fun floatBuf(a: FloatArray): FloatBuffer = ByteBuffer.allocateDirect(a.size * 4).order(ByteOrder.nativeOrder()).asFloatBuffer().apply { put(a); position(0) }

    private fun setup(frontSize: Size) {
        dpy = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
        val v = IntArray(2); EGL14.eglInitialize(dpy, v, 0, v, 1)
        val attrs = intArrayOf(EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8, EGL14.EGL_ALPHA_SIZE, 8,
            EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGLExt.EGL_RECORDABLE_ANDROID, 1, EGL14.EGL_NONE)
        val cfg = arrayOfNulls<EGLConfig>(1); val n = IntArray(1)
        EGL14.eglChooseConfig(dpy, attrs, 0, cfg, 0, 1, n, 0)
        ctx = EGL14.eglCreateContext(dpy, cfg[0], EGL14.EGL_NO_CONTEXT, intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE), 0)
        surf = EGL14.eglCreateWindowSurface(dpy, cfg[0], encoderInput, intArrayOf(EGL14.EGL_NONE), 0)
        EGL14.eglMakeCurrent(dpy, surf, surf, ctx)

        prog = program(
            "attribute vec4 aPos; attribute vec4 aTex; uniform mat4 uTex; varying vec2 v; void main(){ gl_Position = aPos; v = (uTex * aTex).xy; }",
            "#extension GL_OES_EGL_image_external : require\nprecision mediump float; varying vec2 v; uniform samplerExternalOES s; void main(){ gl_FragColor = texture2D(s, v); }")
        val t = IntArray(2); GLES20.glGenTextures(2, t, 0)
        for (id in t) {
            GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, id)
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_LINEAR)
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_LINEAR)
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_WRAP_S, GLES20.GL_CLAMP_TO_EDGE)
            GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_WRAP_T, GLES20.GL_CLAMP_TO_EDGE)
        }
        texBack = t[0]; texFront = t[1]
        stBack = SurfaceTexture(texBack).apply { setDefaultBufferSize(maxOf(out.width, out.height), minOf(out.width, out.height)) }   // the camera delivers landscape
        stFront = SurfaceTexture(texFront).apply { setDefaultBufferSize(frontSize.width, frontSize.height) }
        backSurface = Surface(stBack); frontSurface = Surface(stFront)
        stFront.setOnFrameAvailableListener({ frontNew = true }, handler)
        stBack.setOnFrameAvailableListener({ draw() }, handler)
    }

    private fun shader(type: Int, src: String): Int = GLES20.glCreateShader(type).also { GLES20.glShaderSource(it, src); GLES20.glCompileShader(it) }
    private fun program(vs: String, fs: String): Int = GLES20.glCreateProgram().also {
        GLES20.glAttachShader(it, shader(GLES20.GL_VERTEX_SHADER, vs)); GLES20.glAttachShader(it, shader(GLES20.GL_FRAGMENT_SHADER, fs)); GLES20.glLinkProgram(it)
    }

    // the front picture comes out as people see it (not a mirror image; checked on an S25 with text on a shirt), like
    // the front camera's own file in TWO FILES mode. Only the on-screen preview is mirrored, as selfie cameras are.
    private fun drawTex(texId: Int, st: SurfaceTexture, tc: FloatBuffer, pos: FloatBuffer = quad) {
        GLES20.glUseProgram(prog)
        val aPos = GLES20.glGetAttribLocation(prog, "aPos"); val aTex = GLES20.glGetAttribLocation(prog, "aTex")
        GLES20.glEnableVertexAttribArray(aPos); GLES20.glVertexAttribPointer(aPos, 2, GLES20.GL_FLOAT, false, 0, pos)
        GLES20.glEnableVertexAttribArray(aTex); GLES20.glVertexAttribPointer(aTex, 2, GLES20.GL_FLOAT, false, 0, tc)
        st.getTransformMatrix(m)
        GLES20.glUniformMatrix4fv(GLES20.glGetUniformLocation(prog, "uTex"), 1, false, m, 0)
        GLES20.glActiveTexture(GLES20.GL_TEXTURE0); GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, texId)
        GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4)
    }

    private fun draw() {
        if (released) return
        stBack.updateTexImage()
        if (frontNew) { frontNew = false; stFront.updateTexImage() }
        val W = out.width; val H = out.height
        GLES20.glViewport(0, 0, W, H)
        drawTex(texBack, stBack, tex)
        // the corner box, in the sensor frame: which corner ends up bottom-right after the file's rotation
        val w = (minOf(W, H) * 0.30f).toInt(); val h = if (H > W) w * 16 / 9 else w * 9 / 16
        val mg = (minOf(W, H) * 0.04f).toInt(); val e = maxOf(2, minOf(W, H) / 300)
        val (cx, cyDown) = when (rotation) { 90 -> 1 to 0; 180 -> 0 to 0; 270 -> 0 to 1; else -> 1 to 1 }   // frame x right, y down
        val x = if (cx == 1) W - mg - w else mg
        val yDown = if (cyDown == 1) H - mg - h else mg
        val y = H - yDown - h                                       // GL: origin bottom-left
        GLES20.glEnable(GLES20.GL_SCISSOR_TEST)
        GLES20.glScissor(x - e, y - e, w + 2 * e, h + 2 * e); GLES20.glClearColor(0.95f, 0.91f, 0.88f, 1f); GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT)
        GLES20.glDisable(GLES20.GL_SCISSOR_TEST)
        GLES20.glViewport(x, y, w, h)
        drawTex(texFront, stFront, tex)
        EGLExt.eglPresentationTimeANDROID(dpy, surf, stBack.timestamp)
        EGL14.eglSwapBuffers(dpy, surf)
    }

    fun release() {
        released = true
        handler.post {
            try { backSurface.release(); frontSurface.release(); stBack.release(); stFront.release() } catch (_: Exception) {}
            EGL14.eglMakeCurrent(dpy, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
            EGL14.eglDestroySurface(dpy, surf); EGL14.eglDestroyContext(dpy, ctx); EGL14.eglTerminate(dpy)
            thread.quitSafely()
        }
    }
}
