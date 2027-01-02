YAML::Node EncodePose(const PoseDriverComponent& c)
{
    YAML::Node list(YAML::NodeType::Sequence);
    for (auto& d : c.Drivers)
    {
        YAML::Node v;
        v["Name"] = d.Name;
        if (d.Solver != PoseSolver::Gaussian)
            v["Solver"] = int(d.Solver);
        if (d.Radius != 1)
            v["Radius"] = d.Radius;
        for (auto& i : d.Inputs)
        {
            YAML::Node n;
            n["Kind"] = int(i.Kind);
            if (!i.Joint.empty())
                n["Source"] = i.Joint;
            if (!i.Other.empty())
                n["Other"] = i.Other;
            if (!i.Driver.empty())
                n["Driver"] = i.Driver;
            if (i.EntityA)
                n["EntityA"] = i.EntityA;
            if (i.EntityB)
                n["EntityB"] = i.EntityB;
            if (i.Scale != 1)
                n["Scale"] = i.Scale;
            if (i.Weight != 1)
                n["Weight"] = i.Weight;
            if (i.Axis != glm::vec3(1, 0, 0))
                n["Axis"] = Vector(i.Axis, 3);
            if (i.Reference != glm::quat(1, 0, 0, 0))
                n["Reference"] = Vector(i.Reference, 4);
            v["Inputs"].push_back(n);
        }
        for (auto& o : d.Outputs)
        {
            YAML::Node n;
            n["Name"]   = o.Name;
            n["Target"] = o.Target;
            if (o.Kind != PoseTarget::Shape)
                n["Kind"] = int(o.Kind);
            if (o.Replace)
                n["Replace"] = true;
            if (o.Clamp)
                n["Clamp"] = true;
            if (o.Lower != 0)
                n["Lower"] = o.Lower;
            if (o.Upper != 1)
                n["Upper"] = o.Upper;
            if (o.Axis != glm::vec3(1, 0, 0))
                n["Axis"] = Vector(o.Axis, 3);
            if (o.Curve.Interpolation != TrackInterpolation::Linear)
                n["Interpolation"] = int(o.Curve.Interpolation);
            for (auto& key : o.Curve.Keys)
                n["Keys"].push_back(std::vector<double> {key.Time, key.Value});
            v["Outputs"].push_back(n);
        }
        for (auto& p : d.Samples)
        {
            YAML::Node n;
            for (auto x : p.Inputs)
                n["Inputs"].push_back(Vector(x, 4));
            n["Outputs"] = p.Outputs;
            v["Samples"].push_back(n);
        }
        list.push_back(v);
    }
    return list;
}
PoseDriverComponent DecodePose(const YAML::Node& list)
{
    PoseDriverComponent c;
    Require(list.IsSequence(), "Invalid pose drivers");
    for (auto v : list)
    {
        auto& d  = c.Drivers.emplace_back();
        d.Name   = v["Name"].as<std::string>();
        d.Solver = PoseSolver(v["Solver"].as<int>(0));
        d.Radius = v["Radius"].as<float>(1);
        for (auto n : v["Inputs"])
        {
            auto& i   = d.Inputs.emplace_back();
            i.Kind    = PoseSource(n["Kind"].as<int>());
            i.Joint   = n["Source"].as<std::string>("");
            i.Other   = n["Other"].as<std::string>("");
            i.Driver  = n["Driver"].as<std::string>("");
            i.EntityA = n["EntityA"].as<uint64_t>(0);
            i.EntityB = n["EntityB"].as<uint64_t>(0);
            i.Scale   = n["Scale"].as<float>(1);
            i.Weight  = n["Weight"].as<float>(1);
            if (n["Axis"])
                i.Axis = Vec3(n["Axis"]);
            if (n["Reference"])
            {
                auto q      = Vec4(n["Reference"]);
                i.Reference = {q.w, q.x, q.y, q.z};
            }
        }
        for (auto n : v["Outputs"])
        {
            auto& o   = d.Outputs.emplace_back();
            o.Name    = n["Name"].as<std::string>();
            o.Target  = n["Target"].as<std::string>();
            o.Kind    = PoseTarget(n["Kind"].as<int>(0));
            o.Replace = n["Replace"].as<bool>(false);
            o.Clamp   = n["Clamp"].as<bool>(false);
            o.Lower   = n["Lower"].as<float>(0);
            o.Upper   = n["Upper"].as<float>(1);
            if (n["Axis"])
                o.Axis = Vec3(n["Axis"]);
            o.Curve.Interpolation = TrackInterpolation(n["Interpolation"].as<int>(int(TrackInterpolation::Linear)));
            for (auto key : n["Keys"])
                o.Curve.Keys.push_back({key[0].as<double>(), Number(key[1])});
        }
        for (auto n : v["Samples"])
        {
            auto& p = d.Samples.emplace_back();
            for (auto x : n["Inputs"])
                p.Inputs.push_back(Vec4(x));
            p.Outputs = n["Outputs"].as<std::vector<float>>();
        }
    }
    return c;
}