#include "cbnetwork/cbnetwork.hpp"
#include "nlohmann/json.hpp"
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <algorithm>
#include <chrono>
#include <sys/resource.h>

using namespace cbnetwork;
namespace fs = std::filesystem;
using json = nlohmann::json;

struct BenchResults {
    std::string run_name = "ParallelPipeline";
    double p1_ms = 0.0;
    double p2_ms = 0.0;
    double p3_ms = 0.0;
    double total_ms = 0.0;
    long max_rss_kb = 0;
    size_t local_attractors_count = 0;
    size_t compatible_pairs_count = 0;
    size_t global_attractors_count = 0;
    bool success = false;
};

static long get_max_rss() {
  struct rusage usage;
  getrusage(RUSAGE_SELF, &usage);
  return usage.ru_maxrss;
}

std::string get_filename(int sample_id, const std::string &type) {
  return "cbn_sample_" + std::to_string(sample_id) + "_" + type;
}

void log_to_csv(const std::string &filename, const BenchResults &res, int sample_id, int topology, int networks, int vars) {
  bool file_exists = fs::exists(filename);
  std::ofstream out(filename, std::ios_base::app);
  if (!out.is_open()) return;
  if (!file_exists) out << "sample_id,run_name,topology,n_networks,n_vars,p1_ms,p2_ms,p3_ms,max_rss_kb,local_attractors,pairs,fields\n";
  out << sample_id << "," << res.run_name << "," << topology << "," << networks << "," << vars << ","
      << std::fixed << std::setprecision(4) << res.p1_ms << ","
      << std::fixed << std::setprecision(4) << res.p2_ms << ","
      << std::fixed << std::setprecision(4) << res.p3_ms << ","
      << res.max_rss_kb << "," << res.local_attractors_count << ","
      << res.compatible_pairs_count << "," << res.global_attractors_count << "\n";
}

void export_summary_json(int sample_id, std::shared_ptr<CBN> cbn, const BenchResults &res, const std::string &output_dir, const std::string& input_id, int v_topology) {
  std::string filepath = output_dir + "/" + get_filename(sample_id, "summary.json");
  json j_out;
  j_out["topology_metadata"] = {
      {"v_topology", v_topology},
      {"topology_id", input_id},
      {"n_networks", (int)cbn->l_local_networks.size()},
      {"n_var_network", (int)cbn->get_n_local_variables()},
      {"n_edges", (int)cbn->l_directed_edges.size()}
  };
  j_out["counts"] = {
      {"local_attractors", res.local_attractors_count},
      {"compatible_pairs", res.compatible_pairs_count},
      {"attractor_fields", res.global_attractors_count},
      {"active_global_scenes", cbn->d_global_scenes_count.size()}
  };
  j_out["global_scenes_counts"] = cbn->d_global_scenes_count;
  j_out["performance"] = {
      {"step_1_ms", res.p1_ms},
      {"step_2_ms", res.p2_ms},
      {"step_3_ms", res.p3_ms},
      {"total_ms", res.total_ms},
      {"max_rss_kb", (double)res.max_rss_kb},
      {"success", res.success}
  };
  std::ofstream out(filepath);
  if (out.is_open()) out << j_out.dump(4) << std::endl;
}

void export_network_structure_json(int sample_id, std::shared_ptr<CBN> cbn, const std::string &output_dir) {
  std::string filepath = output_dir + "/" + get_filename(sample_id, "network_structure.json");
  cbn->save_network_to_json(filepath);
}

void export_full_trace_json(int sample_id, std::shared_ptr<CBN> cbn, const BenchResults &res, const std::string &output_dir, const std::string& input_id, int v_topology) {
  std::string filepath = output_dir + "/" + get_filename(sample_id, "dynamics.json");
  json j_out;

  // 1. Topology Metadata
  j_out["topology_metadata"] = {
      {"v_topology", v_topology},
      {"topology_id", input_id},
      {"n_networks", (int)cbn->l_local_networks.size()},
      {"n_var_network", (int)cbn->get_n_local_variables()}
  };

  // 2. Pipeline Execution
  json j_pipeline;

  // Step 1: Local Attractors
  json j_step1 = json::array();
  for (auto const& net : cbn->l_local_networks) {
      for (auto const& scene : net->local_scenes) {
          json j_net_scene;
          j_net_scene["network_id"] = net->index;
          j_net_scene["applied_function"] = "Logic_CNF";

          json j_local_scenario = json::array();
          if (!scene->l_values.empty()) {
              for (char c : scene->l_values.at(0)) j_local_scenario.push_back(c - '0');
          }
          j_net_scene["local_scenario"] = j_local_scenario;

          json j_attrs = json::array();
          for (auto const& attr : scene->l_attractors) {
              json j_attr;
              j_attr["attractor_id"] = attr->l_index;
              j_attr["global_id"] = attr->g_index;
              j_attr["length"] = (int)attr->l_states.size();

              json j_states_unpacked = json::array();
              for (auto const& state : attr->l_states) {
                  json j_state_vars;
                  for (size_t i = 0; i < net->internal_variables.size(); ++i) {
                      j_state_vars["var_" + std::to_string(net->internal_variables.at(i))] = state->l_variable_values.at(i);
                  }
                  j_states_unpacked.push_back(j_state_vars);
              }
              j_attr["states_unpacked"] = j_states_unpacked;
              j_attrs.push_back(j_attr);
          }
          j_net_scene["attractors"] = j_attrs;
          j_step1.push_back(j_net_scene);
      }
  }
  j_pipeline["step_1_local_attractors"] = j_step1;

  // Step 2: Compatible Pairs
  json j_step2 = json::array();
  for (auto const& edge : cbn->l_directed_edges) {
      for (int val : {0, 1}) {
          if (edge->d_comp_pairs_attractors_by_value.count(val)) {
              for (auto const& p : edge->d_comp_pairs_attractors_by_value.at(val)) {
                  json j_pair;
                  j_pair["source_network"] = edge->output_local_network;
                  j_pair["target_network"] = edge->input_local_network;
                  j_pair["source_attractor_id"] = p.first;
                  j_pair["target_attractor_id"] = p.second;
                  j_pair["coupling_value"] = val;
                  j_pair["is_compatible"] = true;
                  j_step2.push_back(j_pair);
              }
          }
      }
  }
  j_pipeline["step_2_compatible_pairs"] = j_step2;

  // Step 3: Global Fields
  json j_step3;
  j_step3["global_scenes_counts"] = cbn->d_global_scenes_count;
  j_step3["active_global_scenes"] = cbn->d_global_scenes_count.size();

  json j_fields = json::array();
  for (auto const& [id, field] : cbn->d_attractor_fields) {
      json j_f;
      j_f["field_id"] = id;
      j_f["attractor_indices"] = field;

      json j_assembled = json::array();
      for (int g_idx : field) {
          if (cbn->d_local_attractors.count(g_idx)) {
              auto info = cbn->d_local_attractors.at(g_idx);
              json j_inf;
              j_inf["net"] = std::get<0>(info);
              j_inf["attr"] = g_idx;
              j_assembled.push_back(j_inf);
          }
      }
      j_f["assembled_from_attractors"] = j_assembled;

      json j_global_unpacked = json::array();
      json j_global_state_vars;
      for (int g_idx : field) {
          auto attr_ptr = cbn->get_local_attractor_by_index(g_idx);
          if (attr_ptr && !attr_ptr->l_states.empty()) {
              auto net = cbn->get_network_by_index(attr_ptr->network_index);
              if (net) {
                  auto first_state = attr_ptr->l_states.at(0);
                  for (size_t i = 0; i < net->internal_variables.size(); ++i) {
                      j_global_state_vars["var_" + std::to_string(net->internal_variables.at(i))] = first_state->l_variable_values.at(i);
                  }
              }
          }
      }
      j_global_unpacked.push_back(j_global_state_vars);
      j_f["global_state_unpacked"] = j_global_unpacked;

      j_fields.push_back(j_f);
  }
  j_step3["attractor_fields"] = j_fields;
  j_pipeline["step_3_global_fields"] = j_step3;

  j_out["counts"] = {
      {"local_attractors", res.local_attractors_count},
      {"compatible_pairs", res.compatible_pairs_count},
      {"attractor_fields", res.global_attractors_count},
      {"active_global_scenes", cbn->d_global_scenes_count.size()}
  };
  j_out["pipeline_execution"] = j_pipeline;

  // 3. Performance Metrics
  j_out["performance"] = {
      {"step_1_ms", res.p1_ms},
      {"step_2_ms", res.p2_ms},
      {"step_3_ms", res.p3_ms},
      {"total_ms", res.total_ms},
      {"max_rss_kb", (double)res.max_rss_kb},
      {"success", res.success}
  };

  std::ofstream out(filepath);
  if (out.is_open()) out << j_out.dump(4) << std::endl;
}

int main(int argc, char **argv) {
  int n_samples = 100, n_networks = 12, n_vars = 10, topology = 3;
  unsigned int seed = 0;
  bool debug_dump = false;
  bool summary_only = false;
  std::string custom_output_file = "", custom_output_dir = "", input_json = "";
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--samples" && i + 1 < argc) n_samples = std::stoi(argv[++i]);
    else if ((arg == "--networks" || arg == "--nodes") && i + 1 < argc) n_networks = std::stoi(argv[++i]);
    else if (arg == "--vars" && i + 1 < argc) n_vars = std::stoi(argv[++i]);
    else if (arg == "--topology" && i + 1 < argc) topology = std::stoi(argv[++i]);
    else if (arg == "--seed" && i + 1 < argc) seed = static_cast<unsigned int>(std::stoul(argv[++i]));
    else if (arg == "--output" && i + 1 < argc) custom_output_file = argv[++i];
    else if (arg == "--dir" && i + 1 < argc) custom_output_dir = argv[++i];
    else if (arg == "--input" && i + 1 < argc) { input_json = argv[++i]; n_samples = 1; }
    else if (arg == "--debug-dump") debug_dump = true;
    else if (arg == "--summary-only") summary_only = true;
  }
  std::string output_dir = custom_output_dir.empty() ? "../experiments/results" : custom_output_dir;
  fs::create_directories(output_dir);
  std::string output_file = custom_output_file.empty() ? output_dir + "/benchmark_results.csv" : custom_output_file;

  std::string input_id = "random_gen";
  if (!input_json.empty()) {
      input_id = fs::path(input_json).stem().string();
  }

  for (int s = 0; s < n_samples; ++s) {
    int sample_id = s + 1;
    try {
      std::shared_ptr<CBN> cbn;
      unsigned int sample_seed = (seed == 0) ? 0 : (seed + static_cast<unsigned int>(s));
      if (!input_json.empty()) {
        cbn = CBN::load_network_from_json(input_json);
      } else {
        cbn = CBN::cbn_generator(topology, n_networks, n_vars, 1, 1, 2, 3, -1,
                                 std::make_shared<OrCoupling>(), sample_seed);
      }
      if (!cbn)
        throw std::runtime_error("CBN load failed");

      int actual_networks = static_cast<int>(cbn->l_local_networks.size());
      int actual_vars = cbn->get_n_local_variables();
      int actual_topology = cbn->o_global_topology ? cbn->o_global_topology->v_topology : topology;

      if (input_json.empty() && !summary_only)
        export_network_structure_json(sample_id, cbn, output_dir);

      BenchResults results;
      auto start_total = std::chrono::high_resolution_clock::now();

      auto start1 = std::chrono::high_resolution_clock::now();
      cbn->find_local_attractors();
      auto end1 = std::chrono::high_resolution_clock::now();
      results.p1_ms = std::chrono::duration<double, std::milli>(end1 - start1).count();

      auto start2 = std::chrono::high_resolution_clock::now();
      cbn->find_compatible_pairs();
      auto end2 = std::chrono::high_resolution_clock::now();
      results.p2_ms = std::chrono::duration<double, std::milli>(end2 - start2).count();

      auto start3 = std::chrono::high_resolution_clock::now();
      cbn->mount_attractor_fields();
      auto end3 = std::chrono::high_resolution_clock::now();
      results.p3_ms = std::chrono::duration<double, std::milli>(end3 - start3).count();

      cbn->count_fields_by_global_scenes();

      auto end_total = std::chrono::high_resolution_clock::now();
      results.total_ms = std::chrono::duration<double, std::milli>(end_total - start_total).count();
      results.max_rss_kb = get_max_rss();
      results.local_attractors_count = cbn->get_n_local_attractors();
      results.compatible_pairs_count = cbn->get_n_pair_attractors();
      results.global_attractors_count = cbn->get_n_attractor_fields();
      results.success = true;

      if (debug_dump) {
         std::cout << "\n--- DEBUG DUMP: LOCAL ATTRACTORS ---" << std::endl;
         cbn->show_local_attractors();
         std::cout << "\n--- DEBUG DUMP: COMPATIBLE PAIRS ---" << std::endl;
         cbn->show_attractor_pairs();
         std::cout << "\n--- DEBUG DUMP: ATTRACTOR FIELDS ---" << std::endl;
         cbn->show_stable_attractor_fields();
      }
      log_to_csv(output_file, results, sample_id, actual_topology, actual_networks, actual_vars);
      if (summary_only) {
        export_summary_json(sample_id, cbn, results, output_dir, input_id, actual_topology);
      } else {
        export_full_trace_json(sample_id, cbn, results, output_dir, input_id, actual_topology);
      }

    } catch (const std::exception &e) {
      std::cerr << "Error: " << e.what() << std::endl;
      return 1;
    }
  }
  return 0;
}
