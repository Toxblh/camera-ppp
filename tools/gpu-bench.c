/* How fast can the GPU complete green and gather 8 RAW frames? Same arithmetic as process.c. */
#include <epoxy/egl.h>
#include <epoxy/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#define W 4208
#define H 3120
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static GLuint prog(const char *fs) { const char *vs = "#version 300 es\nvoid main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);gl_Position=vec4(p*2.-1.,0,1);}"; GLuint p = glCreateProgram(); GLint ok; char log[800]; for (int i = 0; i < 2; i++) { GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER); glShaderSource(s, 1, i ? &fs : &vs, 0); glCompileShader(s); glGetShaderiv(s, GL_COMPILE_STATUS, &ok); if (!ok) { glGetShaderInfoLog(s, 800, 0, log); puts(log); exit(1); } glAttachShader(p, s); } glLinkProgram(p); return p; }
static GLuint tex(GLenum f, int w, int h) { GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t); glTexStorage2D(GL_TEXTURE_2D, 1, f, w, h); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); return t; }
int main(int c, char **v)
{
	EGLDisplay d = eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, 0, 0); eglInitialize(d, 0, 0); eglBindAPI(EGL_OPENGL_ES_API); EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE }; EGLContext x = eglCreateContext(d, EGL_NO_CONFIG_KHR, 0, ca); eglMakeCurrent(d, 0, 0, x);
	printf("float target %d, half %d, blend %d\n", epoxy_has_gl_extension("GL_EXT_color_buffer_float"), epoxy_has_gl_extension("GL_EXT_color_buffer_half_float"), epoxy_has_gl_extension("GL_EXT_float_blend"));
	GLuint p1 = prog("#version 300 es\nprecision highp float;uniform sampler2D r;out vec4 o;float R(ivec2 q){return texelFetch(r,q,0).r;}void main(){ivec2 q=ivec2(gl_FragCoord.xy);float c=R(q);if(((q.x+q.y)&1)==1){o=vec4(c,0,0,1);return;}"
		"float l=R(q-ivec2(1,0)),g=R(q+ivec2(1,0)),u=R(q-ivec2(0,1)),b=R(q+ivec2(0,1)),h=2.*c-R(q-ivec2(2,0))-R(q+ivec2(2,0)),v=2.*c-R(q-ivec2(0,2))-R(q+ivec2(0,2));float gh=abs(l-g)+abs(h)+.003,gv=abs(u-b)+abs(v)+.003,wh=gv*gv,wv=gh*gh;float e=(wh*(.5*(l+g)+.25*h)+wv*(.5*(u+b)+.25*v))/(wh+wv);o=vec4(e,c-e,0,1);}");
	GLuint p2 = prog("#version 300 es\nprecision highp float;uniform highp sampler2D g;uniform ivec2 off;uniform float wg[9],wd[9];layout(location=0)out vec4 n;layout(location=1)out vec4 m;void main(){ivec2 q=ivec2(gl_FragCoord.xy)+off;vec3 a=vec3(0),b=vec3(1e-5);for(int j=-1;j<=1;j++)for(int i=-1;i<=1;i++){ivec2 s=q+ivec2(i,j);vec2 t=texelFetch(g,s,0).rg;int k=(j+1)*3+i+1;bool gr=((s.x+s.y)&1)==1;float w=gr?wg[k]:wg[k]*.18;a.r+=w*t.r;b.r+=w;if(!gr){if((s.y&1)==0){a.g+=wd[k]*t.g;b.g+=wd[k];}else{a.b+=wd[k]*t.g;b.b+=wd[k];}}}n=vec4(a,0);m=vec4(b,0);}");
	unsigned char *raw = malloc(W * H); GLuint t[8]; double t0 = now(); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	for (int i = 0; i < 8; i++) { FILE *f = fopen(v[1 + i % (c - 1)], "rb"); if (!f || fread(raw, W, H, f) != H) return 1; fclose(f); if (!i) t0 = now(); t[i] = tex(GL_R8, W, H); glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RED, GL_UNSIGNED_BYTE, raw); } glFinish(); printf("upload 8 (with file reads) %.0f ms\n", now() - t0);
	GLuint gd = tex(GL_RG16F, W, H), n = tex(GL_RGBA16F, W, H), m = tex(GL_RGBA16F, W, H), fb[2]; glGenFramebuffers(2, fb); glBindFramebuffer(GL_FRAMEBUFFER, fb[0]); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gd, 0); glBindFramebuffer(GL_FRAMEBUFFER, fb[1]); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, n, 0); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, m, 0); GLenum db[] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 }; glDrawBuffers(2, db); printf("status %x\n", glCheckFramebufferStatus(GL_FRAMEBUFFER)); glViewport(0, 0, W, H); GLuint va; glGenVertexArrays(1, &va); glBindVertexArray(va);
	float w[9]; for (int i = 0; i < 9; i++) w[i] = .1f + i * .05f;
	for (int run = 0; run < 3; run++) {
		glBindFramebuffer(GL_FRAMEBUFFER, fb[1]); glClearColor(0, 0, 0, 0); glClear(GL_COLOR_BUFFER_BIT); glFinish(); double a = 0, b = 0;
		for (int i = 0; i < 8; i++) {
			double q = now(); glDisable(GL_BLEND); glBindFramebuffer(GL_FRAMEBUFFER, fb[0]); glUseProgram(p1); glBindTexture(GL_TEXTURE_2D, t[i]); glDrawArrays(GL_TRIANGLES, 0, 3); glFinish(); a += now() - q; q = now();
			glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE); glBindFramebuffer(GL_FRAMEBUFFER, fb[1]); glUseProgram(p2); glBindTexture(GL_TEXTURE_2D, gd); glUniform2i(glGetUniformLocation(p2, "off"), i, i); glUniform1fv(glGetUniformLocation(p2, "wg"), 9, w); glUniform1fv(glGetUniformLocation(p2, "wd"), 9, w); glDrawArrays(GL_TRIANGLES, 0, 3); glFinish(); b += now() - q;
		}
		printf("8 frames: green %.0f ms, gather %.0f ms, total %.0f ms\n", a, b, a + b);
	}
	printf("gl error %x\n", glGetError()); return 0;
}
