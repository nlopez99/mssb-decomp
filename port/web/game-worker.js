import { Runner } from './runner.js';

const runner = new Runner((message, transfer) => postMessage(message, transfer));
onmessage = ({ data }) => runner.receive(data);
