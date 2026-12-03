import { DurableObject } from "cloudflare:workers";

// =====================================================
// CONFIGURATION
// =====================================================

const PORT = 8000;
const CONTAINER_NAME = "r101-ml-singleton";
const INACTIVITY_TIMEOUT_MS = 2 * 60 * 1000;

const corsHeaders = {
  "Access-Control-Allow-Origin": "*",
  "Access-Control-Allow-Methods": "GET, POST, OPTIONS",
  "Access-Control-Allow-Headers": "Content-Type, Authorization",
  "Cache-Control": "no-store"
};

// =====================================================
// JSON RESPONSE
// =====================================================

function jsonResponse(data, status = 200) {
  return new Response(JSON.stringify(data), {
    status,
    headers: {
      ...corsHeaders,
      "Content-Type": "application/json"
    }
  });
}

// =====================================================
// DURABLE OBJECT: PYTHON AI CONTAINER
// =====================================================

export class MLContainer extends DurableObject {

  constructor(ctx, env) {
    super(ctx, env);

    this.starting = undefined;
    this.monitoring = undefined;
  }

  // ---------------------------------------------------
  // RECEIVE AND FORWARD REQUESTS TO PYTHON
  // ---------------------------------------------------

  async fetch(request) {

    this.starting ??= this.startAndWaitForPort()
      .finally(() => {
        this.starting = undefined;
      });

    await this.starting;

    const url = new URL(request.url);

    url.protocol = "http:";
    url.hostname = "container";
    url.port = String(PORT);

    const forwarded = new Request(url, request);

    forwarded.headers.delete("host");

    // Token sudah diperiksa oleh Worker.
    // Jangan meneruskan token rahasia ke Python.
    forwarded.headers.delete("authorization");

    return this.ctx.container
      .getTcpPort(PORT)
      .fetch(forwarded);
  }

  // ---------------------------------------------------
  // START CONTAINER AND CHECK PYTHON READINESS
  // ---------------------------------------------------

  async startAndWaitForPort() {

    const container = this.ctx.container;

    if (!container) {
      throw new Error("ML Container binding tidak ditemukan");
    }

    if (!container.running) {

      container.start({
        image: container.images.base,
        instance: "lite",
        enableInternet: false
      });

    }

    this.observeExit();

    await container.setInactivityTimeout(
      INACTIVITY_TIMEOUT_MS
    );

    const port = container.getTcpPort(PORT);

    // Tunggu sampai FastAPI benar-benar siap.
    for (let attempt = 0; attempt < 100; attempt++) {

      try {

        const response = await port.fetch(
          "http://container/health",
          {
            signal: AbortSignal.timeout(1000)
          }
        );

        await response.body?.cancel();

        if (response.ok) {
          return;
        }

      } catch {
        // Container mungkin masih dalam proses startup.
      }

      await scheduler.wait(200);

    }

    throw new Error(
      "Python AI Container belum siap pada port 8000"
    );

  }

  // ---------------------------------------------------
  // MONITOR CONTAINER PROCESS
  // ---------------------------------------------------

  observeExit() {

    if (this.monitoring) {
      return;
    }

    this.monitoring = this.ctx.container
      .monitor()

      .then(() => {
        console.log("ML Container stopped normally");
      })

      .catch((error) => {
        console.error(
          "ML Container error:",
          error
        );
      })

      .finally(() => {
        this.monitoring = undefined;
      });

    this.ctx.waitUntil(this.monitoring);

  }

}

// =====================================================
// MAIN CLOUDFLARE WORKER
// =====================================================

export default {

  async fetch(request, env) {

    const url = new URL(request.url);

    const path = url.pathname;
    const method = request.method;

    // -------------------------------------------------
    // CORS
    // -------------------------------------------------

    if (method === "OPTIONS") {

      return new Response(null, {
        status: 204,
        headers: corsHeaders
      });

    }

    // -------------------------------------------------
    // ROUTE VALIDATION
    // -------------------------------------------------

    const validHealth =
      path === "/health" && method === "GET";

    const validPrediction =
      path === "/predict" && method === "POST";

    if (!validHealth && !validPrediction) {

      return jsonResponse({
        ok: false,
        error: "endpoint_not_found",
        available_endpoints: [
          "GET /health",
          "POST /predict"
        ]
      }, 404);

    }

    // -------------------------------------------------
    // TOKEN VALIDATION
    // -------------------------------------------------

    if (!env.ML_API_TOKEN) {

      return jsonResponse({
        ok: false,
        error: "ml_api_token_not_configured"
      }, 500);

    }

    const authorization =
      request.headers.get("Authorization");

    if (
      authorization !== `Bearer ${env.ML_API_TOKEN}`
    ) {

      return jsonResponse({
        ok: false,
        error: "unauthorized"
      }, 401);

    }

    // -------------------------------------------------
    // ROUTE TO SINGLETON CONTAINER
    // -------------------------------------------------

    try {

      const container = env.ML_CONTAINER.getByName(
        CONTAINER_NAME
      );

      const response = await container.fetch(request);

      const headers = new Headers(response.headers);

      Object.entries(corsHeaders).forEach(
        ([key, value]) => {
          headers.set(key, value);
        }
      );

      return new Response(response.body, {
        status: response.status,
        statusText: response.statusText,
        headers
      });

    } catch (error) {

      console.error(
        "ML Container request failed:",
        error
      );

      return jsonResponse({
        ok: false,
        error: "ml_container_unavailable",
        message: String(error.message || error)
      }, 502);

    }

  }

};  