import { serve } from "../src/index.js";

serve({
  fetch() {
    return new Response("hello from psbun\n");
  },
});
