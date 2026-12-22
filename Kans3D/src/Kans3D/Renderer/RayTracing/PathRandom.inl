R"(
uint rng;
uint pcg(uint v) {
    uint s=v*747796405u+2891336453u;
    uint x=((s>>((s>>28u)+4u))^s)*277803737u;
    return (x>>22u)^x;
}
float random01(){return float(pcg(rng++)>>8u)*(1./16777216.);}
)"
